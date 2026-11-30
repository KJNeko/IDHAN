#include "DownloadService.hpp"

#include <folly/File.h>
#include <folly/FileUtil.h>
#include <folly/ScopeGuard.h>
#include <folly/coro/BlockingWait.h>
#include <spdlog/spdlog.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "Session.hpp"
#include "bindings/fetch/NetworkContext.hpp"
#include "session/ParserHost.hpp"
#include "session/SessionRequests.hpp"

namespace idhan::downloader
{

static Json::Value readQueueSync( const std::filesystem::path& path )
{
	if ( !std::filesystem::exists( path ) ) return Json::Value { Json::arrayValue };

	std::ifstream input { path };
	Json::Value value;
	if ( !input || !Json::parseFromStream( Json::CharReaderBuilder {}, input, &value, nullptr ) )
		throw std::runtime_error { "Invalid downloader queue file: " + path.string() };

	return value;
}

static void writeQueueSync( const std::filesystem::path& path, const Json::Value& value )
{
	const auto text { Json::writeString( Json::StreamWriterBuilder {}, value ) };
	auto temporary { path.string() + ".XXXXXX" };
	const int descriptor { ::mkstemp( temporary.data() ) };
	if ( descriptor < 0 ) throw std::system_error { errno, std::generic_category(), "Creating downloader queue" };

	const auto remove { folly::makeGuard( [ &temporary ] { ::unlink( temporary.c_str() ); } ) };
	const folly::File file { descriptor, true };
	if ( folly::writeFull( file.fd(), text.data(), text.size() ) != static_cast< ssize_t >( text.size() ) )
		throw std::system_error { errno, std::generic_category(), "Writing downloader queue" };

	if ( ::fsync( file.fd() ) != 0 ) throw std::system_error { errno, std::generic_category(), "Syncing downloader queue" };

	std::filesystem::rename( temporary, path );
}

DownloadService::DownloadService(
	std::filesystem::path parser_dir,
	std::filesystem::path queue_path,
	js::JSExecutors executors,
	std::shared_ptr< ParserHost > host ) :
  m_network( executors.network ? executors.network : network::ctx() ),
  m_downloader( std::move( parser_dir ), js::JSExecutors { executors.js, executors.work, m_network } ),
  m_host( std::move( host ) ),
  m_queue_path( std::move( queue_path ) ),
  m_executor( executors.js )
{
	if ( !m_host ) throw std::invalid_argument { "Downloader requires a parser host" };

	const auto snapshot { readQueueSync( m_queue_path ) };
	const Json::Value* sessions { &snapshot };
	bool named {};
	if ( snapshot.isObject() )
	{
		named = snapshot[ "version" ] == Json::Value { 2 };
		if ( !named && snapshot[ "version" ] != Json::Value { 1 } )
			throw std::invalid_argument { "Unsupported downloader queue version" };

		sessions = &snapshot[ "sessions" ];
	}

	if ( !sessions->isArray() ) throw std::invalid_argument { "Invalid saved downloader sessions" };

	if ( named )
	{
		const auto& next_id { snapshot[ "next_id" ] };
		if ( !next_id.isInt64() || next_id.asInt64() < 1 )
			throw std::invalid_argument { "Invalid next downloader session ID" };

		m_next_id = next_id.asInt64();
	}

	for ( const auto& value : *sessions )
	{
		if ( !named )
		{
			m_sessions.emplace(
				m_next_id++, ManagedSession { "Restored download", Session::restore( m_downloader, value ) } );
			continue;
		}

		if ( !value.isObject() || !value[ "id" ].isInt64() || !value[ "name" ].isString() )
			throw std::invalid_argument { "Invalid saved named downloader session" };

		const auto id { value[ "id" ].asInt64() };
		if ( id < 1 || id >= m_next_id || m_sessions.contains( id ) )
			throw std::invalid_argument { "Invalid saved downloader session ID" };

		const auto& subscription { value[ "is_subscription" ] };
		if ( value.isMember( "is_subscription" ) && !subscription.isBool() )
			throw std::invalid_argument { "Invalid saved downloader subscription flag" };

		m_sessions.emplace(
			id,
			ManagedSession { value[ "name" ].asString(),
			                 Session::restore( m_downloader, value[ "queue" ] ),
			                 subscription.isBool() && subscription.asBool() } );
	}

	if ( snapshot.isObject() ) m_network->restoreHostLanes( snapshot[ "hosts" ] );

	const std::lock_guard lock { m_mutex };
	for ( auto& [ id, session ] : m_sessions ) start( id, session );
}

DownloadService::~DownloadService()
{
	try
	{
		shutdownSync();
	}
	catch ( const std::exception& error )
	{
		spdlog::error( "Failed to save downloader queue: {}", error.what() );
	}
}

void DownloadService::start( const DownloadSessionID id, ManagedSession& session )
{
	if ( session.started || !session.queue->hasPending() ) return;

	m_work.add( folly::coro::co_withExecutor( m_executor, run( id, session.queue ) ) );
	session.started = true;
}

void DownloadService::submit( std::vector< std::string > urls )
{
	if ( urls.empty() ) throw std::invalid_argument { "A download session needs at least one URL" };

	(void)create( "Download session", std::move( urls ) );
}

DownloadSessionInfo DownloadService::create( std::string name, std::vector< std::string > urls )
{
	return createSession( std::move( name ), std::move( urls ), false );
}

DownloadSessionInfo DownloadService::createSubscription( std::string name, std::vector< std::string > urls )
{
	return createSession( std::move( name ), std::move( urls ), true );
}

DownloadSessionInfo DownloadService::createSession(
	std::string name,
	std::vector< std::string > urls,
	const bool is_subscription )
{
	if ( name.find_first_not_of( " \t\r\n" ) == std::string::npos )
		throw std::invalid_argument { "A download session needs a name" };

	auto queue { std::make_shared< Session >( m_downloader, std::move( urls ) ) };
	const std::lock_guard lock { m_mutex };
	if ( m_stopping ) throw std::runtime_error { "Downloader is shutting down" };

	if ( m_next_id == std::numeric_limits< DownloadSessionID >::max() )
		throw std::overflow_error { "No more download session IDs are available" };

	const auto id { m_next_id++ };
	auto& session {
		m_sessions.emplace( id, ManagedSession { name, std::move( queue ), is_subscription } ).first->second
	};
	start( id, session );
	return { id, std::move( name ), is_subscription };
}

std::expected< std::size_t, DownloadSessionMutationError > DownloadService::addUrls(
	const DownloadSessionID id,
	std::vector< std::string > urls,
	const DownloadSessionAccess access )
{
	const std::lock_guard lock { m_mutex };
	if ( m_stopping ) return std::unexpected( DownloadSessionMutationError::unavailable );

	const auto found { m_sessions.find( id ) };
	if ( found == m_sessions.end() ) return std::unexpected( DownloadSessionMutationError::not_found );

	auto& session { found->second };
	if ( session.is_subscription && access == DownloadSessionAccess::client )
		return std::unexpected( DownloadSessionMutationError::server_managed );

	if ( urls.empty() ) throw std::invalid_argument { "Supply at least one URL" };

	for ( const auto& url : urls ) (void)parseHttpUrl( url );

	std::size_t queued {};
	for ( auto& url : urls ) queued += session.queue->enqueue( { .url = std::move( url ), .tags = {} } );

	start( id, session );
	return queued;
}

std::vector< DownloadSessionInfo > DownloadService::list() const
{
	const std::lock_guard lock { m_mutex };
	std::vector< DownloadSessionInfo > sessions;
	sessions.reserve( m_sessions.size() );
	for ( const auto& [ id, session ] : m_sessions )
		sessions.push_back( { id, session.name, session.is_subscription } );

	return sessions;
}

std::optional< DownloadSessionStatus > DownloadService::status( const DownloadSessionID id ) const
{
	const std::lock_guard lock { m_mutex };
	const auto found { m_sessions.find( id ) };
	if ( found == m_sessions.end() ) return std::nullopt;

	const auto& session { found->second };
	return DownloadSessionStatus { { id, session.name, session.is_subscription }, session.queue->progress() };
}

std::expected< void, DownloadSessionMutationError > DownloadService::remove(
	const DownloadSessionID id,
	const DownloadSessionAccess access )
{
	const std::lock_guard lock { m_mutex };
	if ( m_stopping ) return std::unexpected( DownloadSessionMutationError::unavailable );

	const auto found { m_sessions.find( id ) };
	if ( found == m_sessions.end() ) return std::unexpected( DownloadSessionMutationError::not_found );

	if ( found->second.is_subscription && access == DownloadSessionAccess::client )
		return std::unexpected( DownloadSessionMutationError::server_managed );

	found->second.queue->requestStop();
	m_sessions.erase( found );
	return {};
}

folly::coro::Task<> DownloadService::run( const DownloadSessionID id, std::shared_ptr< Session > session )
{
	const auto result { co_await folly::coro::co_awaitTry(
		m_downloader.runSession( std::move( session ), m_host, UnmatchedURL::return_unhandled, true ) ) };
	if ( !result.hasException() ) co_return;

	spdlog::error( "Downloader session {} failed: {}", id, result.exception().what().c_str() );
	const std::lock_guard lock { m_mutex };
	const auto found { m_sessions.find( id ) };
	if ( found != m_sessions.end() ) found->second.started = false;
}

void DownloadService::shutdownSync()
{
	{
		const std::lock_guard lock { m_mutex };
		if ( m_stopping ) return;

		m_stopping = true;
		for ( const auto& [ id, session ] : m_sessions ) session.queue->requestStop();
	}

	m_network->setDraining( true );
	const auto resume_network { folly::makeGuard( [ this ] { m_network->setDraining( false ); } ) };
	folly::coro::blockingWait( m_work.joinAsync() );
	Json::Value snapshot { Json::objectValue };
	snapshot[ "version" ] = 2;
	snapshot[ "next_id" ] = static_cast< Json::Int64 >( m_next_id );
	snapshot[ "hosts" ] = m_network->snapshotHostLanes();
	auto& sessions { snapshot[ "sessions" ] };
	sessions = Json::Value { Json::arrayValue };
	for ( const auto& [ id, session ] : m_sessions )
	{
		Json::Value value { Json::objectValue };
		value[ "id" ] = static_cast< Json::Int64 >( id );
		value[ "name" ] = session.name;
		value[ "is_subscription" ] = session.is_subscription;
		value[ "queue" ] = session.queue->snapshot();
		sessions.append( std::move( value ) );
	}

	writeQueueSync( m_queue_path, snapshot );
}

}
