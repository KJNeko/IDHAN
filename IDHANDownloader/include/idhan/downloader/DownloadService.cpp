#include "DownloadService.hpp"

#include <folly/File.h>
#include <folly/FileUtil.h>
#include <folly/ScopeGuard.h>
#include <folly/coro/BlockingWait.h>
#include <spdlog/spdlog.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "Session.hpp"
#include "bindings/fetch/NetworkContext.hpp"
#include "session/ParserHost.hpp"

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
	if ( snapshot.isObject() )
	{
		if ( snapshot[ "version" ] != Json::Value { 1 } )
			throw std::invalid_argument { "Unsupported downloader queue version" };

		sessions = &snapshot[ "sessions" ];
	}

	if ( !sessions->isArray() ) throw std::invalid_argument { "Invalid saved downloader sessions" };

	std::vector< std::shared_ptr< Session > > restored;
	for ( const auto& value : *sessions ) restored.push_back( Session::restore( m_downloader, value ) );

	if ( snapshot.isObject() ) m_network->restoreHostLanes( snapshot[ "hosts" ] );

	if ( !restored.empty() )
	{
		Json::Value consumed { Json::objectValue };
		consumed[ "version" ] = 1;
		consumed[ "sessions" ] = Json::Value { Json::arrayValue };
		consumed[ "hosts" ] = m_network->snapshotHostLanes();
		writeQueueSync( m_queue_path, consumed );
	}

	const std::lock_guard lock { m_mutex };
	for ( auto& session : restored ) start( std::move( session ) );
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

void DownloadService::start( std::shared_ptr< Session > session )
{
	m_sessions.push_back( session );
	m_work.add( folly::coro::co_withExecutor( m_executor, run( std::move( session ) ) ) );
}

void DownloadService::submit( std::vector< std::string > urls )
{
	if ( urls.empty() ) throw std::invalid_argument { "A download session needs at least one URL" };

	auto session { std::make_shared< Session >( m_downloader, std::move( urls ) ) };
	const std::lock_guard lock { m_mutex };
	if ( m_stopping ) throw std::runtime_error { "Downloader is shutting down" };

	start( std::move( session ) );
}

folly::coro::Task<> DownloadService::run( std::shared_ptr< Session > session )
{
	const auto result { co_await folly::coro::co_awaitTry( m_downloader.runSession( session, m_host ) ) };
	if ( result.hasException() ) spdlog::error( "Downloader session failed: {}", result.exception().what().c_str() );

	if ( session->hasPending() ) co_return;

	const std::lock_guard lock { m_mutex };
	std::erase( m_sessions, session );
}

void DownloadService::shutdownSync()
{
	{
		const std::lock_guard lock { m_mutex };
		if ( m_stopping ) return;

		m_stopping = true;
		for ( const auto& session : m_sessions ) session->requestStop();
	}

	m_network->setDraining( true );
	const auto resume_network { folly::makeGuard( [ this ] { m_network->setDraining( false ); } ) };
	folly::coro::blockingWait( m_work.joinAsync() );
	Json::Value snapshot { Json::objectValue };
	snapshot[ "version" ] = 1;
	snapshot[ "hosts" ] = m_network->snapshotHostLanes();
	auto& sessions { snapshot[ "sessions" ] };
	sessions = Json::Value { Json::arrayValue };
	for ( const auto& session : m_sessions )
	{
		if ( session->hasPending() ) sessions.append( session->snapshot() );
	}

	writeQueueSync( m_queue_path, snapshot );
}

}
