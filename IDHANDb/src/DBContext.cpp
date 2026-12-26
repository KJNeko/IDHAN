#include "idhan/db/DBContext.hpp"

#include <algorithm>
#include <stdexcept>
#include <thread>
#include <utility>

#include "idhan/db/DBOperation.hpp"
#include "idhan/db/DBReactor.hpp"

namespace idhan::db
{

DBContext::DBContext( DBConfig config, folly::Executor::KeepAlive<> application_executor ) :
  m_config( std::move( config ) ),
  m_application_executor( std::move( application_executor ) ),
  m_reactor(
	  std::make_shared< DBReactor >(
		  m_config.worker_threads == 0 ?
			  std::min(
				  m_config.connections + m_config.transaction_connections,
				  std::max< std::size_t >( 2, std::thread::hardware_concurrency() / 2 ) ) :
			  m_config.worker_threads ) ),
  m_pool( std::make_shared< DBPool >( m_config, m_reactor, m_application_executor ) )
{
	if ( s_instance != nullptr ) throw std::runtime_error( "A DBContext already exists for this process" );

	s_instance = this;
}

DBContext::~DBContext()
{
	if ( s_instance == this ) s_instance = nullptr;
}

DBContext& DBContext::instance()
{
	if ( s_instance == nullptr ) throw std::runtime_error( "No DBContext has been constructed yet" );

	return *s_instance;
}

runtime::Task<> DBContext::start()
{
	if ( PQisthreadsafe() != 1 ) throw std::runtime_error( "libpq must be built with thread safety enabled" );

	m_reactor->start();
	try
	{
		co_await m_pool->start();
	}
	catch ( ... )
	{
		m_reactor->stop();
		throw;
	}
}

DBTask DBContext::query( std::string sql, DBBindings bindings, QueryOptions options )
{
	auto operation {
		std::make_shared< DBOperation >( std::move( sql ), std::move( bindings ), options, m_application_executor )
	};

	auto pool { m_pool };
	operation->setStarter( [ pool = std::move( pool ) ]( std::shared_ptr< DBOperation > queued )
	                       { pool->submit( std::move( queued ) ); } );

	return DBTask { std::move( operation ) };
}

runtime::Task< DBTransaction > DBContext::transaction()
{
	co_return co_await m_pool->transaction();
}

std::vector< ConnectionStats > DBContext::stats() const
{
	return m_pool->stats();
}

runtime::Task<> DBContext::vacuumAnalyze( std::function< void( const VacuumProgress& ) > report )
{
	// VACUUM needs standalone commands. A short-lived management session keeps
	// long maintenance work out of request pipelines and their statement timeout.
	DBReactor reactor { 1 };
	reactor.start();
	auto connection = std::make_shared< DBConnection >( 0, ConnectionRole::management, m_config, reactor );
	co_await connection->connect();
	const auto execute = [ & ]( std::string sql, DBBindings bindings = {} )
	{
		auto operation = std::make_shared< DBOperation >(
			std::move( sql ), std::move( bindings ), QueryOptions {}, m_application_executor );
		operation->setStarter( [ connection ]( std::shared_ptr< DBOperation > queued )
		                       { connection->enqueue( std::move( queued ) ); } );
		return DBTask { std::move( operation ) };
	};

	// Have PostgreSQL quote the identifiers. ONLY lets us visit each partition
	// once and report its progress separately from the parent statistics.
	DBBindings bindings;
	bindings.bind( m_config.schema );
	const auto tables {
		co_await execute(
			R"SQL(
			SELECT pg_catalog.format('%I.%I', n.nspname, c.relname), c.relkind = 'p',
			       pg_catalog.has_table_privilege(c.oid, 'MAINTAIN')
			       OR pg_catalog.pg_has_role(d.datdba, 'USAGE')
			FROM pg_catalog.pg_class c
			JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
			JOIN pg_catalog.pg_database d ON d.datname = current_database()
			WHERE n.nspname = $1 AND c.relkind IN ('r', 'm', 'p')
			ORDER BY c.relkind = 'p', c.relname
		)SQL",
			std::move( bindings ) )
			.rows< std::string, bool, bool >()
	};

	VacuumProgress progress { .total = tables.size() };
	for ( const auto& [ table, partitioned, allowed ] : tables )
	{
		progress.current_table = table;
		report( progress );
		// PostgreSQL can skip inaccessible tables with just a warning.
		if ( !allowed )
		{
			progress.failures.push_back( table + ": missing MAINTAIN privilege" );
			continue;
		}
		try
		{
			// Partitioned parents have statistics but no heap to vacuum.
			const auto command = partitioned ? "ANALYZE ONLY " : "VACUUM (ANALYZE) ONLY ";
			co_await execute( command + table ).result();
			++progress.completed;
		}
		catch ( const DBQueryError& error )
		{
			progress.failures.push_back( table + ": " + error.what() );
		}
	}
	progress.current_table.clear();
	report( progress );
	co_await connection->drain();
}

runtime::Task<> DBContext::drain()
{
	try
	{
		co_await m_pool->drain();
	}
	catch ( ... )
	{
		m_reactor->stop();
		throw;
	}

	m_reactor->stop();
}

} // namespace idhan::db
