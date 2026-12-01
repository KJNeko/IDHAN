#include "DownloadService.hpp"

#include <folly/ScopeGuard.h>
#include <folly/coro/BlockingWait.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "idhan/db/DBContext.hpp"
#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"
#include "idhan/downloader/session/ParserHost.hpp"

namespace idhan::downloader
{

DownloadService::DownloadService(
	std::filesystem::path parser_dir,
	js::JSExecutors executors,
	std::shared_ptr< ParserHost > host,
	db::DBContext& db ) :
  m_db( db ),
  m_network( executors.network ? executors.network : network::ctx() ),
  m_downloader( std::move( parser_dir ), js::JSExecutors { executors.js, executors.work, m_network } ),
  m_host( std::move( host ) ),
  m_executor( executors.js )
{
	if ( !m_host ) throw std::invalid_argument { "Downloader requires a parser host" };
}

DownloadService::~DownloadService()
{
	try
	{
		shutdownSync();
	}
	catch ( const std::exception& error )
	{
		spdlog::error( "Downloader shutdown failed: {}", error.what() );
	}
}

runtime::Task<> DownloadService::restore()
{
	const auto lock { co_await m_mutex.co_scoped_lock() };
	const auto hosts { co_await db::readDownloadHosts( m_db ) };
	if ( !hosts.isNull() ) m_network->restoreHostLanes( hosts );

	auto pending { co_await db::restoreDownloadQueue( m_db ) };
	std::map< DownloadSessionID, std::vector< SessionEntry > > sessions;
	for ( auto& item : pending ) sessions[ item.session_id ].push_back( std::move( item.entry ) );

	for ( auto& [ id, entries ] : sessions ) schedule( id, std::move( entries ) );
}

SessionEntry DownloadService::entryFor( std::string url ) const
{
	auto identity { m_downloader.identify( url ) };
	return {
		.url = std::move( url ),
		.tags = {},
		.normalized_url = std::move( identity.normalized ),
		.parser = std::move( identity.parser ),
		.url_class = std::move( identity.url_class ),
		.origin = std::move( identity.origin ),
		.comparison_key = std::move( identity.comparison_key )
	};
}

void DownloadService::schedule( const DownloadSessionID id, std::vector< SessionEntry > entries )
{
	if ( entries.empty() ) return;

	auto [ found, created ] { m_sessions.try_emplace( id ) };
	auto& session { found->second };
	if ( created )
		session.queue = std::make_shared< Session >( m_downloader, db::downloadSessionPersistence( m_db, id ) );

	for ( auto& entry : entries ) session.queue->schedule( std::move( entry ) );

	if ( session.started ) return;

	m_work.add( folly::coro::co_withExecutor( m_executor, run( id, session.queue ) ) );
	session.started = true;
}

runtime::Task< DownloadSessionInfo > DownloadService::create(
	std::optional< std::string > name, std::vector< std::string > urls )
{
	return createSession( std::move( name ), std::move( urls ), false );
}

runtime::Task< DownloadSessionInfo > DownloadService::createSubscription( std::string name, std::vector< std::string > urls )
{
	return createSession( std::move( name ), std::move( urls ), true );
}

runtime::Task< DownloadSessionInfo > DownloadService::createSession(
	std::optional< std::string > name, std::vector< std::string > urls, const bool is_subscription )
{
	if ( name && name->find_first_not_of( " \t\r\n" ) == std::string::npos )
		throw std::invalid_argument { "A download session needs a name" };

	std::vector< SessionEntry > queued;
	queued.reserve( urls.size() );
	for ( auto& url : urls ) queued.push_back( entryFor( std::move( url ) ) );

	const auto lock { co_await m_mutex.co_scoped_lock() };
	if ( m_stopping ) throw std::runtime_error { "Downloader is shutting down" };

	auto transaction { co_await m_db.transaction() };
	auto info { co_await db::createDownloadSession( transaction, std::move( name ), is_subscription ) };
	for ( auto& entry : queued ) entry.id = co_await db::addDownloadUrl( transaction, info.id, entry );

	co_await transaction.commit();
	std::erase_if( queued, []( const SessionEntry& entry ) { return entry.id == 0; } );
	schedule( info.id, std::move( queued ) );
	co_return info;
}

runtime::Task< std::expected< std::size_t, DownloadSessionMutationError > > DownloadService::addUrls(
	const DownloadSessionID id, std::vector< std::string > urls, const DownloadSessionAccess access )
{
	const auto lock { co_await m_mutex.co_scoped_lock() };
	if ( m_stopping ) co_return std::unexpected( DownloadSessionMutationError::unavailable );

	auto transaction { co_await m_db.transaction() };
	const auto subscription { co_await db::lockDownloadSession( transaction, id ) };
	if ( !subscription.has_value() ) co_return std::unexpected( DownloadSessionMutationError::not_found );

	if ( *subscription && access == DownloadSessionAccess::client )
		co_return std::unexpected( DownloadSessionMutationError::server_managed );

	if ( urls.empty() ) throw std::invalid_argument { "Supply at least one URL" };

	std::vector< SessionEntry > queued;
	queued.reserve( urls.size() );
	for ( auto& url : urls )
	{
		auto entry { entryFor( std::move( url ) ) };
		entry.id = co_await db::addDownloadUrl( transaction, id, entry );
		if ( entry.id != 0 ) queued.push_back( std::move( entry ) );
	}

	co_await transaction.commit();
	const auto count { queued.size() };
	schedule( id, std::move( queued ) );
	co_return count;
}

runtime::Task< std::vector< DownloadSessionInfo > > DownloadService::list() const
{
	return db::listDownloadSessions( m_db );
}

runtime::Task< std::optional< DownloadSessionStatus > > DownloadService::status( const DownloadSessionID id ) const
{
	return db::downloadSessionStatus( m_db, id );
}

runtime::Task< std::expected< void, DownloadSessionMutationError > > DownloadService::remove(
	const DownloadSessionID id, const DownloadSessionAccess access )
{
	const auto lock { co_await m_mutex.co_scoped_lock() };
	if ( m_stopping ) co_return std::unexpected( DownloadSessionMutationError::unavailable );

	auto transaction { co_await m_db.transaction() };
	const auto subscription { co_await db::lockDownloadSession( transaction, id ) };
	if ( !subscription.has_value() ) co_return std::unexpected( DownloadSessionMutationError::not_found );

	if ( *subscription && access == DownloadSessionAccess::client )
		co_return std::unexpected( DownloadSessionMutationError::server_managed );

	co_await db::removeDownloadSession( transaction, id );
	co_await transaction.commit();
	const auto managed { m_sessions.find( id ) };
	if ( managed != m_sessions.end() )
	{
		managed->second.queue->requestStop();
		m_sessions.erase( managed );
	}

	co_return std::expected< void, DownloadSessionMutationError > {};
}

runtime::Task<> DownloadService::run( const DownloadSessionID id, std::shared_ptr< Session > session )
{
	const auto result { co_await folly::coro::co_awaitTry(
		m_downloader.runSession( std::move( session ), m_host, UnmatchedURL::return_unhandled, true ) ) };
	if ( !result.hasException() ) co_return;

	spdlog::error( "Downloader session {} failed: {}", id, result.exception().what().c_str() );
	const auto lock { co_await m_mutex.co_scoped_lock() };
	const auto found { m_sessions.find( id ) };
	if ( found != m_sessions.end() ) found->second.started = false;
}

runtime::Task<> DownloadService::shutdown()
{
	{
		const auto lock { co_await m_mutex.co_scoped_lock() };
		if ( m_stopping ) co_return;

		m_stopping = true;
		for ( const auto& [ id, session ] : m_sessions ) session.queue->requestStop();
	}

	m_network->setDraining( true );
	const auto resume_network { folly::makeGuard( [ this ] { m_network->setDraining( false ); } ) };
	co_await m_work.joinAsync();
	co_await db::saveDownloadHosts( m_db, m_network->snapshotHostLanes() );
}

void DownloadService::shutdownSync()
{
	folly::coro::blockingWait( shutdown() );
}

}
