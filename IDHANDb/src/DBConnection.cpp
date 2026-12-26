#include "idhan/db/DBConnection.hpp"

#include <folly/coro/Baton.h>
#include <spdlog/spdlog.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

#include "idhan/db/DBError.hpp"
#include "idhan/db/DBOperation.hpp"
#include "idhan/db/DBReactor.hpp"
#include "idhan/db/formatSqlForLog.hpp"

namespace idhan::db
{

[[nodiscard]] std::runtime_error connectionError( PGconn* connection, const char* operation )
{
	const char* detail { connection ? PQerrorMessage( connection ) : "libpq could not allocate a connection" };
	return std::runtime_error( std::format( "{}: {}", operation, detail ) );
}

[[nodiscard]] std::string diagnosticField( const PGresult* result, const int field )
{
	const auto* value { PQresultErrorField( result, field ) };
	return value ? value : "";
}

[[nodiscard]] std::exception_ptr queryError( PGresult* result, const std::uint64_t query_id )
{
	DBDiagnostics diagnostics {
		.sqlstate = diagnosticField( result, PG_DIAG_SQLSTATE ),
		.severity = diagnosticField( result, PG_DIAG_SEVERITY_NONLOCALIZED ),
		.message = diagnosticField( result, PG_DIAG_MESSAGE_PRIMARY ),
		.detail = diagnosticField( result, PG_DIAG_MESSAGE_DETAIL ),
		.hint = diagnosticField( result, PG_DIAG_MESSAGE_HINT ),
		.context = diagnosticField( result, PG_DIAG_CONTEXT ),
		.schema = diagnosticField( result, PG_DIAG_SCHEMA_NAME ),
		.table = diagnosticField( result, PG_DIAG_TABLE_NAME ),
		.column = diagnosticField( result, PG_DIAG_COLUMN_NAME ),
		.data_type = diagnosticField( result, PG_DIAG_DATATYPE_NAME ),
		.constraint = diagnosticField( result, PG_DIAG_CONSTRAINT_NAME ),
		.query_id = query_id,
	};

	if ( diagnostics.message.empty() ) diagnostics.message = PQresultErrorMessage( result );

	if ( diagnostics.sqlstate == "57014" ) return std::make_exception_ptr( DBQueryTimeout( std::move( diagnostics ) ) );

	if ( diagnostics.sqlstate.starts_with( "23" ) )
		return std::make_exception_ptr( DBConstraintError( std::move( diagnostics ) ) );

	return std::make_exception_ptr( DBQueryError( std::move( diagnostics ) ) );
}

std::shared_ptr< DBOperation > DBConnection::getHead() const
{
	std::lock_guard lock { queue_mutex };
	if ( !inflight.empty() ) return inflight.front();
	return nullptr;
}

void DBConnection::failPending( std::exception_ptr error )
{
	decltype( queued ) pending;
	decltype( inflight ) sent;
	{
		std::lock_guard lock( queue_mutex );
		state.store( ConnectionState::failed, std::memory_order_release );
		pending.swap( queued );
		sent.swap( inflight );
	}

	// Closing the socket also releases any open transaction on the broken session.
	closeSession();
	for ( const auto& operation : sent ) operation->fail( error );
	for ( const auto& operation : pending ) operation->fail( error );
	drained.post();
}

void DBConnection::retireHead()
{
	{
		std::lock_guard lock { queue_mutex };
		inflight.pop_front();
		if ( !inflight.empty() ) inflight.front()->m_head_at = std::chrono::steady_clock::now();
	}
	postDrainedIfIdle();
}

void DBConnection::postDrainedIfIdle()
{
	std::lock_guard lock { queue_mutex };
	if ( queued.empty() && inflight.empty() ) drained.post();
}

void DBConnection::logQueryTiming( const DBOperation& operation ) const
{
	using namespace std::chrono;

	// Only the connection worker advances these timestamps. The consumer may already own the result.
	const auto end { operation.m_completed_at ? operation.m_completed_at : operation.m_first_result_at };
	if ( !end ) return;

	const auto elapsed { duration_cast< milliseconds >( *end - operation.m_submitted_at ) };
	const auto level { elapsed >= config.slow_query_threshold ? spdlog::level::warn : spdlog::level::trace };
	if ( !spdlog::should_log( level ) ) return;

	const auto before_send { duration_cast< milliseconds >( operation.m_sent_at - operation.m_submitted_at ) };
	const auto behind_others { duration_cast< milliseconds >( operation.m_head_at - operation.m_sent_at ) };
	const auto after_send { duration_cast< milliseconds >( *end - operation.m_sent_at ) };
	const auto first { operation.m_first_result_at };

	spdlog::log(
		level,
		"PostgreSQL query {}: {} ms since submission, {} ms before send, {} ms since send "
		"({} ms behind earlier queries, {} ms from pipeline head to first result, {} ms after first result), "
		"connection {}, backend PID {}, query {}, ahead at send {}, predecessor {}, rows {}: {}",
		operation.m_completed_at ? "complete" : "first result",
		elapsed.count(),
		before_send.count(),
		after_send.count(),
		behind_others.count(),
		first ? std::to_string( duration_cast< milliseconds >( *first - operation.m_head_at ).count() ) : "n/a",
		first ? std::to_string( duration_cast< milliseconds >( *end - *first ).count() ) : "n/a",
		id,
		PQbackendPID( connection ),
		operation.id(),
		operation.m_ahead_at_send,
		operation.m_predecessor_id,
		operation.m_result_rows,
		formatSqlForLog( operation.sql() ) );
}

bool DBConnection::hasWork() const
{
	std::lock_guard lock { queue_mutex };
	return !queued.empty() || !inflight.empty();
}

DBConnection::DBConnection(
	const std::uint64_t connection_id,
	const ConnectionRole connection_role,
	DBConfig connection_config,
	DBReactor& connection_reactor ) :
  id( connection_id ),
  role( connection_role ),
  config( std::move( connection_config ) ),
  reactor( connection_reactor )
{}

DBConnection::~DBConnection()
{
	closeSession();
}

void DBConnection::closeSession() noexcept
{
	if ( connection ) PQfinish( std::exchange( connection, nullptr ) );
}

runtime::Task<> DBConnection::connectImpl( std::shared_ptr< DBConnection > self )
{
	ConnectionState expected { ConnectionState::cold };
	if ( self->state.compare_exchange_strong( expected, ConnectionState::connecting, std::memory_order_acq_rel ) )
		self->wake();

	co_await self->connected;
	if ( self->connect_error ) std::rethrow_exception( self->connect_error );
}

runtime::Task<> DBConnection::connect()
{
	return connectImpl( shared_from_this() );
}

void DBConnection::enqueue( std::shared_ptr< DBOperation > operation )
{
	if ( !operation ) throw std::invalid_argument( "Cannot enqueue a null database operation" );
	operation->markQueued();

	{
		std::lock_guard lock( queue_mutex );
		if ( failed() ) throw std::runtime_error( "PostgreSQL connection has failed" );
		if ( draining ) throw std::logic_error( "PostgreSQL connection is draining" );
		queued.push_back( std::move( operation ) );
		drained.reset();
	}
	wake();
}

void DBConnection::wake()
{
	reactor.schedule( shared_from_this() );
}

void DBConnection::processWork()
{
	const auto current_state { state.load( std::memory_order_acquire ) };

	switch ( current_state )
	{
		case ConnectionState::connecting:
			[[fallthrough]];
		case ConnectionState::configuring:
			processHandshake( current_state );
			return;
		case ConnectionState::connected:
			try
			{
				processConnectedWork();
			}
			catch ( ... )
			{
				failPending( std::current_exception() );
			}
			return;
		case ConnectionState::cold:
		case ConnectionState::failed:
			return;
	}
}

void DBConnection::processConnectedWork()
{
	constexpr std::size_t dispatch_budget { connection_operation_budget };
	const bool use_pipeline { role != ConnectionRole::management };
	for ( std::size_t dispatched = 0; dispatched < dispatch_budget; ++dispatched )
	{
		auto operation { beginDispatch( use_pipeline ) };
		if ( !operation ) break;
		if ( !operation->beginSend() )
		{
			std::lock_guard lock( queue_mutex );
			inflight.pop_back();
			continue;
		}
		if ( !operation->send( connection, use_pipeline ) )
			throw connectionError( connection, "Could not send PostgreSQL operation" );

		if ( spdlog::should_log( spdlog::level::trace ) )
		{
			const auto delay { operation->m_sent_at - operation->m_submitted_at };
			spdlog::trace(
				"PostgreSQL query sent: {} ms since submission, connection {}, backend PID {}, query {}, "
				"ahead at send {}, predecessor {}: {}",
				std::chrono::duration_cast< std::chrono::milliseconds >( delay ).count(),
				id,
				PQbackendPID( connection ),
				operation->id(),
				operation->m_ahead_at_send,
				operation->m_predecessor_id,
				formatSqlForLog( operation->sql() ) );
		}
	}
	postDrainedIfIdle();

	const int flush { PQflush( connection ) };
	if ( flush < 0 ) throw connectionError( connection, "Could not flush PostgreSQL operations" );

	if ( PQconsumeInput( connection ) != 1 )
		throw connectionError( connection, "Could not read PostgreSQL operation results" );

	std::size_t retrieved { 0 };
	if ( PQisBusy( connection ) == 0 )
	{
		bool advanced_delimiter { false };
		for ( ; retrieved < connection_operation_budget; ++retrieved )
		{
			if ( PQisBusy( connection ) != 0 ) break;

			PGresult* raw { PQgetResult( connection ) };
			if ( raw == nullptr )
			{
				std::shared_ptr< DBOperation > head { getHead() };

				if ( use_pipeline && head && head->needsSynchronization() && !advanced_delimiter )
				{
					advanced_delimiter = true;
					continue;
				}

				if ( !use_pipeline && head )
				{
					head->complete();
					logQueryTiming( *head );
					retireHead();
				}
				break;
			}

			advanced_delimiter = false;
			const auto status { PQresultStatus( raw ) };
			std::shared_ptr< DBOperation > head { getHead() };
			if ( !head )
			{
				PQclear( raw );
				throw std::runtime_error( "PostgreSQL returned a result without an operation ledger entry" );
			}

			if ( status == PGRES_PIPELINE_SYNC )
			{
				PQclear( raw );
				head->complete();
				logQueryTiming( *head );
				retireHead();
				continue;
			}

			if ( status == PGRES_TUPLES_OK || status == PGRES_COMMAND_OK )
			{
				head->acceptResult( DBResult { raw } );
				logQueryTiming( *head );
				continue;
			}

			const auto error { queryError( raw, head->id() ) };
			PQclear( raw );
			head->acceptFailure( error );
			logQueryTiming( *head );
		}
	}

	if ( hasWork() )
	{
		const auto socket { PQsocket( connection ) };
		if ( socket < 0 ) throw connectionError( connection, "PostgreSQL connection has no socket" );

		reactor.watch( shared_from_this(), socket, flush == 0 ? SocketInterest::read : SocketInterest::read_write );
	}

	bool dispatchable { false };
	{
		std::lock_guard lock { queue_mutex };
		dispatchable = !queued.empty() && ( use_pipeline || inflight.empty() );
	}
	if ( dispatchable || ( retrieved == connection_operation_budget && PQisBusy( connection ) == 0 ) ) wake();
}

void DBConnection::processHandshake( const ConnectionState current_state )
{
	try
	{
		if ( current_state == ConnectionState::connecting && connection == nullptr )
		{
			const auto port { std::to_string( config.port ) };
			const std::array< const char*, 7 > keywords {
				{ "host", "port", "dbname", "user", "password", "client_encoding", nullptr }
			};
			const std::array< const char*, 7 > values {
				{ config.host.c_str(),
				  port.c_str(),
				  config.database.c_str(),
				  config.user.c_str(),
				  config.password.c_str(),
				  "UTF8",
				  nullptr }
			};
			connection = PQconnectStartParams( keywords.data(), values.data(), 0 );
			if ( connection == nullptr ) throw connectionError( nullptr, "Could not start PostgreSQL connection" );
		}

		if ( current_state == ConnectionState::connecting )
		{
			const auto status { PQconnectPoll( connection ) };
			if ( status == PGRES_POLLING_READING || status == PGRES_POLLING_WRITING || status == PGRES_POLLING_ACTIVE )
			{
				const auto socket { PQsocket( connection ) };
				if ( socket < 0 ) throw connectionError( connection, "PostgreSQL connection has no socket" );

				const auto interest {
					status == PGRES_POLLING_READING ? SocketInterest::read :
					status == PGRES_POLLING_WRITING ? SocketInterest::write :
													  SocketInterest::read_write
				};
				reactor.watch( shared_from_this(), socket, interest );
				return;
			}

			if ( status == PGRES_POLLING_FAILED ) throw connectionError( connection, "PostgreSQL connection failed" );

			if ( status != PGRES_POLLING_OK ) throw std::runtime_error( "Unexpected PostgreSQL connection poll state" );

			if ( PQsetnonblocking( connection, 1 ) != 0 )
				throw connectionError( connection, "Could not enable PostgreSQL nonblocking mode" );

			if ( role != ConnectionRole::management && PQenterPipelineMode( connection ) != 1 )
				throw connectionError( connection, "Could not enter PostgreSQL pipeline mode" );

			const auto timeout =
				std::to_string( role == ConnectionRole::management ? 0 : config.statement_timeout.count() );
			const auto search_path { makeSearchPath( config.schema, config.extension_schema ) };
			const std::array< const char*, 2 > values { { timeout.c_str(), search_path.c_str() } };
			constexpr std::array< int, 2 > lengths { { 0, 0 } };
			constexpr std::array< int, 2 > formats { { 0, 0 } };
			constexpr char startup_sql[] =
				//language=postgresql
				R"SQL(
					SELECT
					    set_config('statement_timeout', $1, false),
					    set_config('search_path', $2, false)
				)SQL";
			if ( PQsendQueryParams(
					 connection, startup_sql, 2, nullptr, values.data(), lengths.data(), formats.data(), 0 )
			     != 1 )
				throw connectionError( connection, "Could not configure PostgreSQL connection" );

			if ( role != ConnectionRole::management && PQpipelineSync( connection ) != 1 )
				throw connectionError( connection, "Could not synchronize PostgreSQL startup configuration" );

			this->state.store( ConnectionState::configuring, std::memory_order_release );
		}

		const int flush { PQflush( connection ) };
		if ( flush < 0 ) throw connectionError( connection, "Could not flush PostgreSQL startup configuration" );

		if ( PQconsumeInput( connection ) != 1 )
			throw connectionError( connection, "Could not read PostgreSQL startup configuration" );

		if ( PQisBusy( connection ) == 0 )
		{
			bool startup_delimiter { false };
			bool reading_results { true };
			while ( reading_results )
			{
				PGresult* result { PQgetResult( connection ) };
				if ( result == nullptr )
				{
					if ( role != ConnectionRole::management && !saw_startup_sync && !startup_delimiter )
					{
						startup_delimiter = true;
						continue;
					}
					reading_results = false;
					continue;
				}

				const auto result_status { PQresultStatus( result ) };
				if ( result_status == PGRES_PIPELINE_SYNC )
					saw_startup_sync = true;
				else if ( result_status != PGRES_TUPLES_OK && result_status != PGRES_COMMAND_OK )
				{
					const std::string detail { PQresultErrorMessage( result ) };
					PQclear( result );
					throw std::runtime_error( "PostgreSQL startup configuration failed: " + detail );
				}
				PQclear( result );
			}
		}

		const bool configured = role == ConnectionRole::management ? PQisBusy( connection ) == 0 : saw_startup_sync;
		if ( configured )
		{
			this->state.store( ConnectionState::connected, std::memory_order_release );
			connected.post();
			if ( hasWork() ) wake();

			return;
		}

		const auto socket { PQsocket( connection ) };
		if ( socket < 0 ) throw connectionError( connection, "PostgreSQL connection has no socket" );
		reactor.watch( shared_from_this(), socket, flush == 0 ? SocketInterest::read : SocketInterest::read_write );
	}
	catch ( ... )
	{
		connect_error = std::current_exception();
		this->state.store( ConnectionState::failed, std::memory_order_release );
		connected.post();
	}
}

std::shared_ptr< DBOperation > DBConnection::beginDispatch( bool use_pipeline )
{
	std::lock_guard lock { queue_mutex };
	if ( queued.empty() || ( !use_pipeline && !inflight.empty() ) ) return {};

	// Keep the operation visible to drain and failure handling throughout the send.
	queued.front()->m_ahead_at_send = inflight.size();
	if ( !inflight.empty() ) queued.front()->m_predecessor_id = inflight.back()->id();
	inflight.push_back( std::move( queued.front() ) );
	queued.pop_front();
	return inflight.back();
}

ConnectionStats DBConnection::stats() const
{
	std::lock_guard lock( queue_mutex );
	return {
		.id = id,
		.queued = queued.size(),
		.sent = inflight.size(),
		.unfinished = queued.size() + inflight.size(),
		.input_paused = input_paused,
	};
}

void DBConnection::stopAccepting()
{
	std::lock_guard lock( queue_mutex );
	draining = true;
}

runtime::Task<> DBConnection::drainImpl( std::shared_ptr< DBConnection > self )
{
	// Failure handling takes ownership of the queues before notifying consumers.
	do
	{
		co_await self->drained;
	}
	while ( self->hasWork() );
}

runtime::Task<> DBConnection::drain()
{
	return drainImpl( shared_from_this() );
}

} // namespace idhan::db
