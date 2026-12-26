#include "ServerDownloadSessions.hpp"

#include <folly/OperationCancelled.h>
#include <folly/ScopeGuard.h>
#include <folly/coro/Sleep.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <mutex>
#include <ranges>
#include <stdexcept>
#include <utility>

#include "Config.hpp"
#include "DownloadProgress.hpp"
#include "ServerParserHost.hpp"
#include "db/bandwidth.hpp"
#include "db/downloadSessions.hpp"
#include "db/downloaderUserAgents.hpp"
#include "httpapi/DownloaderStateFeed.hpp"
#include "httpapi/EventSessions.hpp"
#include "httpapi/downloadSession.hpp"
#include "idhan/downloader/DeadSubscriptionError.hpp"
#include "idhan/downloader/HttpUrl.hpp"
#include "idhan/downloader/OAuthAuthorizationRequired.hpp"
#include "idhan/downloader/SensitiveQuery.hpp"
#include "idhan/downloader/UnavailableError.hpp"
#include "idhan/downloader/session/QueuedImport.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"
#include "logging/log.hpp"
#include "urls/UrlNormalization.hpp"

namespace idhan::downloader
{

class DownloaderStats
{
	std::mutex m_bandwidth_mutex;
	db::BandwidthLogs m_bandwidth;
	std::mutex m_mutex;
	std::map< DownloadSessionID, Json::Value > m_sessions;
	Json::Value m_network { Json::objectValue };

	void publish()
	{
		using namespace std::chrono;
		Json::UInt64 queued {};
		Json::UInt64 active {};
		Json::Value sessions { Json::arrayValue };
		for ( const auto& [ id, session ] : m_sessions )
		{
			queued += session[ "queued_items" ].asUInt64();
			active += session[ "active_items" ].asUInt64();
			sessions.append( session );
		}

		Json::Value data;
		data[ "observed_at_ms" ] = Json::Int64 {
			duration_cast< milliseconds >( system_clock::now().time_since_epoch() ).count()
		};
		auto& runtime { data[ "runtime" ] };
		runtime[ "active_sessions" ] = Json::UInt64 { m_sessions.size() };
		runtime[ "queued_items" ] = queued;
		runtime[ "active_items" ] = active;
		runtime[ "queued_requests" ] = m_network.get( "queued_requests", 0 );
		runtime[ "active_requests" ] = m_network.get( "active_requests", 0 );
		data[ "sessions" ] = std::move( sessions );
		data[ "network" ] = m_network;
		httpapi::DownloaderStateFeed::global().publishWorkerStats( data );
		publishDownloadProgress( "downloader.stats", "", std::move( data ), std::nullopt );
	}

  public:

	void recordNetwork( const std::string& host, const network::NetworkContext::NetworkSample sample )
	{
		using namespace std::chrono;
		const auto second { floor< seconds >( system_clock::now() ).time_since_epoch().count() };
		const std::lock_guard lock { m_bandwidth_mutex };
		auto& counts { m_bandwidth[ second ][ host ] };
		if ( sample.bytes )
		{
			counts.bytes_received += static_cast< std::int64_t >( sample.bytes );
			return;
		}

		++counts.requests;
		counts.duration_ms += sample.duration_ms;
		if ( sample.canceled )
			++counts.canceled;
		else if ( sample.failed )
			++counts.transport_errors;
		else if ( sample.status >= 500 )
			++counts.server_errors;
		else if ( sample.status >= 400 )
		{
			++counts.client_errors;
			if ( sample.status == 429 ) ++counts.rate_limited;
		}
		else if ( sample.status >= 300 )
			++counts.redirects;
	}

	runtime::Task<> flushBandwidth( db::DBContext& db, const bool final_flush = false )
	{
		db::BandwidthLogs pending;
		{
			const std::lock_guard lock { m_bandwidth_mutex };
			pending.swap( m_bandwidth );
			if ( !final_flush && !pending.empty() )
			{
				using namespace std::chrono;
				const auto current { floor< seconds >( system_clock::now() ).time_since_epoch().count() };
				m_bandwidth.insert( pending.extract( current ) );
			}
		}
		if ( pending.empty() ) co_return;

		try
		{
			co_await db::storeBandwidth( db, pending );
		}
		catch ( const std::exception& error )
		{
			log::error( "Could not persist downloader bandwidth: {}", error.what() );
			const std::lock_guard lock { m_bandwidth_mutex };
			for ( const auto& [ second, hosts ] : pending )
				for ( const auto& [ host, counts ] : hosts ) m_bandwidth[ second ][ host ] += counts;
		}
	}

	void updateSession( const DownloadSessionID id, Json::Value data ) noexcept
	try
	{
		const std::lock_guard lock { m_mutex };
		if ( data.isNull() )
		{
			m_sessions.erase( id );
		}
		else
		{
			data[ "session_id" ] = id;
			m_sessions.insert_or_assign( id, std::move( data ) );
		}
		publish();
	}
	catch ( ... )
	{}

	void updateNetwork( Json::Value data )
	{
		const std::lock_guard lock { m_mutex };
		m_network = std::move( data );
		publish();
	}
};

ServerDownloadSessions::ServerDownloadSessions(
	db::DBContext& db,
	std::shared_ptr< ParserRegistry > registry,
	js::JSExecutors executors ) :
  m_db( db ),
  m_discard_seen_follows( config::getSilentDefault< bool >( "downloader", "discard_seen_follows", true ) ),
  m_executor( executors.js ),
  m_downloader( std::move( registry ), std::move( executors ) ),
  m_values( createServerParserValues() ),
  m_stats( std::make_shared< DownloaderStats >() )
{
	m_downloader.networkContext()->setBandwidthObserver(
		[ stats = m_stats ]( const std::string& host, const auto sample ) { stats->recordNetwork( host, sample ); } );
	m_downloader.networkContext()->setStatsObserver(
		[ stats = std::weak_ptr { m_stats } ]( std::string_view, Json::Value data )
		{
			if ( const auto locked { stats.lock() } ) locked->updateNetwork( std::move( data ) );
		} );
}

ServerDownloadSessions::~ServerDownloadSessions()
{
	try
	{
		stopAdmissionSync();
		folly::coro::co_withExecutor( m_executor, m_work.joinAsync() ).start().get();
		m_downloader.networkContext()->setStatsObserver( {} );
		m_downloader.networkContext()->setBandwidthObserver( {} );
		folly::coro::co_withExecutor( m_executor, m_stats->flushBandwidth( m_db, true ) ).start().get();
	}
	catch ( const std::exception& error )
	{
		log::error( "Downloader shutdown failed: {}", error.what() );
	}
}

runtime::Task<> ServerDownloadSessions::monitorBandwidth()
{
	while ( !m_stopping )
	{
		using namespace std::chrono;
		const auto now { system_clock::now() };
		const auto next { floor< seconds >( now ) + seconds { 1 } };
		co_await folly::coro::sleep( ceil< milliseconds >( next - now ) );
		co_await m_stats->flushBandwidth( m_db );
	}
}

void ServerDownloadSessions::restoreSync()
{
	folly::coro::co_withExecutor( m_executor, restore() ).start().get();
}

runtime::Task<> ServerDownloadSessions::reloadUserAgents()
{
	m_downloader.networkContext()->setUserAgentOverrides( co_await db::downloaderUserAgents( m_db ) );
}

runtime::Task<> ServerDownloadSessions::restore()
{
	m_work.add( folly::coro::co_withExecutor( m_executor, monitorBandwidth() ) );
	co_await reloadUserAgents();

	const auto learned { co_await db::learnedDownloadHosts( m_db ) };
	for ( const auto& [ parser, origin, url_class ] : learned )
	{
		if ( !m_downloader.learnHost( parser, origin, url_class ) )
			log::warn(
				"Skipping learned downloader origin {} for missing parser or URL class: {}/{}",
				origin,
				parser,
				url_class );
	}

	auto work { co_await db::restoreDownloadWork( m_db ) };
	std::vector< SessionUrlID > roots;
	for ( const auto& item : work )
		if ( item.subscription_root && ( roots.empty() || roots.back() != *item.subscription_root ) )
			roots.push_back( *item.subscription_root );

	std::map< SessionUrlID, db::SubscriptionRunCounts > counts;
	const auto restored {
		co_await folly::coro::co_awaitTry( db::subscriptionRunCounts( m_db, std::move( roots ), true ) )
	};
	if ( restored.hasException() )
		log::warn( "Could not read progress for restored subscriptions: {}", restored.exception().what().c_str() );
	else
		for ( const auto& progress : restored.value() ) counts.emplace( progress.root_item, progress );

	std::size_t start_index {};
	while ( start_index < work.size() )
	{
		auto end_index { start_index + 1 };
		while ( end_index < work.size() && work[ end_index ].session == work[ start_index ].session ) ++end_index;

		const auto pending { std::span { work }.subspan( start_index, end_index - start_index ) };
		const auto& first { pending.front() };
		std::optional< db::SubscriptionRunCounts > run;
		// Older retries can precede the unfinished generator's work in the same session.
		const auto resumed {
			std::ranges::find_if( pending, []( const auto& item ) { return item.subscription_root.has_value(); } )
		};
		if ( first.subscription && resumed != pending.end() )
		{
			Json::Value data;
			data[ "mode" ] = first.subscription_synced ? "check" : "sync";
			data[ "resumed" ] = true;
			run = db::SubscriptionRunCounts { first.session, *resumed->subscription_root, 0, 0, std::nullopt, {}, {} };
			if ( const auto found { counts.find( *resumed->subscription_root ) }; found != counts.end() )
			{
				run = found->second;
				describeSubscription( data, run->generator, run->parameters );
				data[ "discovered_count" ] = Json::Int64 { run->discovered_count };
				data[ "imported_count" ] = Json::Int64 { run->imported_count };
				if ( const auto previous { found->second.previous_download_count } )
					data[ "previous_download_count" ] = Json::Int64 { *previous };
			}
			notifyProgress(
				subscriptionProgress( *first.subscription, first.session, resumed->subscription_root ),
				"subscription.started",
				std::move( data ) );
		}
		schedule( pending, first.subscription, first.subscription_synced, std::move( run ) );

		start_index = end_index;
	}
}

runtime::Task< std::optional< DownloadSessionID > > ServerDownloadSessions::create( std::optional< std::string > name )
{
	co_return co_await folly::coro::co_withExecutor( m_executor, createOnExecutor( std::move( name ) ) );
}

runtime::Task< std::optional< DownloadSessionID > > ServerDownloadSessions::createOnExecutor(
	std::optional< std::string > name )
{
	if ( m_stopping ) co_return std::nullopt;

	if ( name && isBlank( *name ) ) throw std::invalid_argument { "A download session needs a name" };

	const auto id { co_await db::createDownloadSession( m_db, std::move( name ) ) };
	sessionChanged( id );
	co_return id;
}

runtime::Task< bool > ServerDownloadSessions::submitUrl( std::string url )
{
	co_return co_await folly::coro::co_withExecutor( m_executor, submitUrlOnExecutor( std::move( url ) ) );
}

runtime::Task< bool > ServerDownloadSessions::submitUrlOnExecutor( std::string url )
{
	if ( m_stopping ) co_return false;

	(void)parseHttpUrl( url );
	db::DownloadSessionWork work { .urls = { std::move( url ) }, .generators = {} };
	auto pending { co_await db::createDownloadSessionWithWork( m_db, std::move( work ) ) };
	itemsAdded( pending );
	schedule( pending );
	co_return true;
}

runtime::Task< std::expected< void, AddDownloadWorkError > > ServerDownloadSessions::addWork(
	const DownloadSessionID id,
	std::vector< std::string > urls,
	std::vector< GeneratorRequest > generators )
{
	co_return co_await folly::coro::co_withExecutor(
		m_executor, addWorkOnExecutor( id, std::move( urls ), std::move( generators ) ) );
}

runtime::Task< std::expected< void, AddDownloadWorkError > > ServerDownloadSessions::addWorkOnExecutor(
	const DownloadSessionID id,
	std::vector< std::string > urls,
	std::vector< GeneratorRequest > generators )
{
	if ( m_stopping ) co_return std::unexpected { AddDownloadWorkError::unavailable };

	if ( urls.empty() && generators.empty() ) throw std::invalid_argument { "Supply at least one URL or generator" };

	for ( const auto& url : urls ) (void)parseHttpUrl( url );

	std::vector< GeneratorInvocation > invocations;
	invocations.reserve( generators.size() );
	for ( auto& generator : generators )
		invocations.push_back( m_downloader.resolveGenerator( std::move( generator ) ) );

	db::DownloadSessionWork work { std::move( urls ), std::move( invocations ) };
	auto pending { co_await db::addDownloadSessionWork( m_db, id, std::move( work ) ) };
	if ( !pending ) co_return std::unexpected { AddDownloadWorkError::missing_session };

	itemsAdded( *pending );
	schedule( *pending );
	co_return std::expected< void, AddDownloadWorkError > {};
}

runtime::Task< RetryDownloadWorkResult > ServerDownloadSessions::retryWork(
	const DownloadSessionID session,
	const SessionUrlID id )
{
	co_return co_await folly::coro::co_withExecutor( m_executor, retryWorkOnExecutor( session, id ) );
}

runtime::Task< RetryDownloadWorkResult > ServerDownloadSessions::retryWorkOnExecutor(
	const DownloadSessionID session,
	const SessionUrlID id )
{
	if ( m_stopping ) co_return RetryDownloadWorkResult::unavailable;

	auto work_e { co_await db::retryDownloadWork( m_db, session, id ) };
	if ( !work_e.has_value() )
	{
		if ( work_e.error() == db::RetryDownloadWorkError::missing_item )
			co_return RetryDownloadWorkResult::missing_item;

		co_return RetryDownloadWorkResult::not_retryable;
	}

	auto& work { work_e.value() };
	schedule( std::span { &work, 1 }, work.subscription, work.subscription_synced );
	co_return RetryDownloadWorkResult::accepted;
}

runtime::Task< std::expected< std::int64_t, AddDownloadWorkError > > ServerDownloadSessions::retryFailed(
	const DownloadSessionID session )
{
	co_return co_await folly::coro::co_withExecutor( m_executor, retryFailedOnExecutor( session ) );
}

runtime::Task< std::expected< std::int64_t, AddDownloadWorkError > > ServerDownloadSessions::retryFailedOnExecutor(
	const DownloadSessionID session )
{
	if ( m_stopping ) co_return std::unexpected { AddDownloadWorkError::unavailable };

	auto work { co_await db::retryFailedDownloadWork( m_db, session ) };
	if ( !work ) co_return std::unexpected { AddDownloadWorkError::missing_session };
	if ( work->empty() ) co_return 0;

	schedule( *work, work->front().subscription, work->front().subscription_synced );
	co_return static_cast< std::int64_t >( work->size() );
}

runtime::Task< db::DownloadRemoval > ServerDownloadSessions::deleteSession( const DownloadSessionID id )
{
	co_return co_await folly::coro::co_withExecutor( m_executor, deleteSessionOnExecutor( id ) );
}

runtime::Task< db::DownloadRemoval > ServerDownloadSessions::deleteSessionOnExecutor( const DownloadSessionID id )
{
	if ( m_active.contains( id ) ) co_return db::DownloadRemoval::busy;

	const auto removed { co_await db::deleteDownloadSession( m_db, id ) };
	if ( removed == db::DownloadRemoval::removed )
	{
		std::erase_if( m_auth_deferred, [ id ]( const auto& entry ) { return entry.second.work.session == id; } );
		sessionChanged( id );
		subscriptionGroupsChanged();
	}
	co_return removed;
}

runtime::Task<> ServerDownloadSessions::notifySessionChanged(
	const DownloadSessionID id,
	const std::optional< SessionUrlID > item )
{
	co_await folly::coro::co_withExecutor(
		m_executor,
		[]( ServerDownloadSessions& service,
		    const DownloadSessionID session,
		    const std::optional< SessionUrlID > changed ) -> runtime::Task<>
		{
			service.sessionChanged( session, changed );
			co_return;
		}( *this, id, item ) );
}

void ServerDownloadSessions::sessionChanged( const DownloadSessionID id, const std::optional< SessionUrlID > item )
{
	m_session_changes.sessions.insert( id );
	if ( item ) m_session_changes.changed_items[ id ].insert( *item );
	scheduleListUpdate();
}

void ServerDownloadSessions::itemsAdded( const std::span< const db::PendingDownloadWork > work )
{
	for ( const auto& item : work ) m_session_changes.added_items[ item.session ].insert( item.id );
	scheduleListUpdate();
}

void ServerDownloadSessions::subscriptionChanged( const SubscriptionID id )
{
	m_changed_subscriptions.insert( id );
	scheduleListUpdate();
}

runtime::Task<> ServerDownloadSessions::subscriptionRecordLinked( const SubscriptionID id )
{
	co_await folly::coro::co_withExecutor(
		m_executor,
		[]( ServerDownloadSessions& service, const SubscriptionID subscription ) -> runtime::Task<>
		{
			service.m_changed_record_totals.insert( subscription );
			service.scheduleListUpdate();
			co_return;
		}( *this, id ) );
}

void ServerDownloadSessions::subscriptionGroupsChanged( const bool sessions_removed )
{
	m_replace_subscription_groups = true;
	m_session_changes.replace |= sessions_removed;
	scheduleListUpdate();
}

void ServerDownloadSessions::scheduleListUpdate()
{
	if ( m_publishing_download_lists || m_stopping ) return;

	const bool state_watched { httpapi::EventSessions::global()->hasEventSubscribers() };
	if ( !state_watched ) httpapi::DownloaderStateFeed::global().invalidate();

	if ( !server::events().hasSubscribersFor( "download-list.changed" ) && !state_watched )
	{
		m_session_changes = {};
		m_changed_subscriptions.clear();
		m_changed_record_totals.clear();
		m_replace_subscription_groups = false;
		return;
	}

	m_publishing_download_lists = true;
	m_work.add( folly::coro::co_withExecutor( m_executor, publishListUpdates() ) );
}

runtime::Task<> ServerDownloadSessions::publishListUpdates()
{
	const auto reset { folly::makeGuard( [ this ] { m_publishing_download_lists = false; } ) };
	while ( !m_stopping
	        && ( !m_session_changes.empty() || !m_changed_subscriptions.empty() || !m_changed_record_totals.empty()
	             || m_replace_subscription_groups ) )
	{
		co_await folly::coro::sleep( std::chrono::milliseconds { 500 } );
		if ( m_stopping ) break;

		auto session_changes { std::exchange( m_session_changes, {} ) };
		const auto sessions { session_changes.sessions };
		const bool replace_sessions { session_changes.replace };
		auto subscriptions { std::exchange( m_changed_subscriptions, {} ) };
		auto totals { std::exchange( m_changed_record_totals, {} ) };
		const bool replace_groups { std::exchange( m_replace_subscription_groups, false ) };

		auto& feed { httpapi::DownloaderStateFeed::global() };
		const bool state_watched { httpapi::EventSessions::global()->hasEventSubscribers() };
		if ( !state_watched ) feed.invalidate();

		const bool full_refresh { replace_groups || !subscriptions.empty() };
		subscriptions.merge( totals );
		if ( state_watched && ( full_refresh || !subscriptions.empty() ) )
		{
			auto refresh {
				full_refresh ? feed.refreshSubscriptions( m_db ) :
							   feed.refreshSubscriptionTotals( m_db, { subscriptions.begin(), subscriptions.end() } )
			};
			const auto refreshed { co_await folly::coro::co_awaitTry( std::move( refresh ) ) };
			if ( refreshed.hasException() )
			{
				log::warn( "Could not publish subscription state: {}", refreshed.exception().what().c_str() );
				m_changed_record_totals.insert( subscriptions.begin(), subscriptions.end() );
				m_replace_subscription_groups |= full_refresh;
			}
		}

		if ( state_watched && !session_changes.empty() )
		{
			const auto refreshed {
				co_await folly::coro::co_awaitTry( feed.refreshSessions( m_db, std::move( session_changes ) ) )
			};
			if ( refreshed.hasException() )
				log::warn( "Could not publish download session state: {}", refreshed.exception().what().c_str() );
		}

		if ( !server::events().hasSubscribersFor( "download-list.changed" ) ) continue;

		try
		{
			auto update { co_await httpapi::downloadListsEvent(
				m_db,
				replace_sessions,
				{ sessions.begin(), sessions.end() },
				replace_groups,
				{ subscriptions.begin(), subscriptions.end() } ) };
			server::events().publish(
				std::move( update.type ),
				{},
				std::move( update.data ),
				{ .retain_snapshot = false, .coalesce = false } );
		}
		catch ( const std::exception& error )
		{
			log::warn( "Could not publish download list update: {}", error.what() );
			m_session_changes.sessions.insert( sessions.begin(), sessions.end() );
			m_changed_subscriptions.insert( subscriptions.begin(), subscriptions.end() );
			m_session_changes.replace |= replace_sessions;
			m_replace_subscription_groups |= replace_groups;
		}
	}
}

runtime::Task< std::vector< DownloadSessionID > > ServerDownloadSessions::activeSessions() const
{
	co_return co_await folly::coro::co_withExecutor(
		m_executor,
		[]( const ServerDownloadSessions& service ) -> runtime::Task< std::vector< DownloadSessionID > >
		{
			std::vector< DownloadSessionID > ids;
			ids.reserve( service.m_active.size() );
			for ( const auto id : service.m_active | std::views::keys ) ids.push_back( id );

			co_return ids;
		}( *this ) );
}

runtime::Task< bool > ServerDownloadSessions::isActive( const DownloadSessionID id ) const
{
	co_return co_await folly::coro::co_withExecutor(
		m_executor,
		[]( const ServerDownloadSessions& service, DownloadSessionID session ) -> runtime::Task< bool >
		{ co_return service.m_active.contains( session ); }( *this, id ) );
}

std::vector< SubscriptionID > ServerDownloadSessions::runningSubscriptionsOnExecutor() const
{
	std::vector< SubscriptionID > running;
	for ( const auto& active : m_active | std::views::values )
		if ( active.subscription ) running.push_back( *active.subscription );

	return running;
}

runtime::Task< std::vector< GeneratorInfo > > ServerDownloadSessions::generators() const
{
	co_return co_await folly::coro::co_withExecutor(
		m_executor,
		[]( const Downloader& downloader ) -> runtime::Task< std::vector< GeneratorInfo > >
		{ co_return downloader.generators(); }( m_downloader ) );
}

void ServerDownloadSessions::schedule(
	const std::span< db::PendingDownloadWork > work,
	const std::optional< SubscriptionID > subscription,
	const bool subscription_check,
	std::optional< db::SubscriptionRunCounts > subscription_run )
{
	if ( work.empty() ) return;

	if ( m_stopping ) return;

	const auto id { work.front().session };
	auto active { m_active.find( id ) };
	const bool idle { active == m_active.end() };
	if ( idle )
	{
		auto session { std::make_shared< Session >(
			m_downloader,
			UnmatchedURL::return_unhandled,
			[ stats = m_stats, id ]( std::string_view, Json::Value data )
			{ stats->updateSession( id, std::move( data ) ); } ) };
		ActiveSession started { std::move( session ), subscription, subscription_check, std::move( subscription_run ) };
		active = m_active.emplace( id, std::move( started ) ).first;
	}
	else if ( subscription )
	{
		active->second.subscription = subscription;
		active->second.subscription_check = subscription_check;
		if ( subscription_run ) active->second.subscription_run = std::move( subscription_run );
	}

	const auto session { active->second.session };
	for ( auto& job : work ) session->pushOnExecutor( makeEntry( session, std::move( job ) ) );

	if ( subscription ) subscriptionChanged( *subscription );
	if ( idle ) m_work.add( folly::coro::co_withExecutor( m_executor, run( id, session ) ) );
}

runtime::Task<> ServerDownloadSessions::run( const DownloadSessionID id, std::shared_ptr< Session > session )
{
	auto& active { m_active.at( id ) };
	while ( true )
	{
		do
		{
			const auto result { co_await folly::coro::co_awaitTry( session->drain() ) };
			if ( result.hasException() )
				log::error( "Download session {} failed: {}", id, result.exception().what().c_str() );
		}
		while ( session->hasIncomingOnExecutor() );

		if ( !active.subscription ) break;

		const auto subscription { *active.subscription };
		const auto run { active.subscription_run };
		const auto root { run ? std::optional { run->root_item } : std::nullopt };
		auto finished { co_await folly::coro::co_awaitTry( db::finishSubscriptionRun( m_db, subscription ) ) };
		if ( finished.hasException() )
		{
			log::error(
				"Subscription {} could not record its run: {}", subscription, finished.exception().what().c_str() );
			Json::Value data;
			if ( run ) describeSubscription( data, run->generator, run->parameters );
			data[ "stage" ] = "finalizing";
			data[ "message" ] = "Could not save the subscription run result";
			notifyProgress( subscriptionProgress( subscription, id, root ), "subscription.error", std::move( data ) );
		}
		else if ( const auto& result { finished.value() }; result )
		{
			Json::Value data;
			if ( run && run->root_item == result->root_item && !run->generator.empty() )
				describeSubscription( data, run->generator, run->parameters );
			else
				describeSubscription( data, result->generator, result->parameters );
			data[ "status" ] = result->error ? "failed" : "completed";
			data[ "next_run_at" ] = Json::Int64 { result->next_run_at };
			data[ "initial_sync_complete" ] = result->initial_sync_complete;
			data[ "dead" ] = result->dead;
			data[ "discovered_count" ] = Json::Int64 { result->discovered_count };
			data[ "imported_count" ] = Json::Int64 { result->imported_count };
			const auto previous {
				run && run->root_item == result->root_item ? run->previous_download_count : std::nullopt
			};
			data[ "previous_download_count" ] = Json::Int64 { previous.value_or( result->previous_download_count ) };
			if ( result->error ) data[ "error" ] = *result->error;
			notifyProgress(
				subscriptionProgress( subscription, result->session, result->root_item ),
				"subscription.finished",
				std::move( data ) );
		}

		if ( !session->hasIncomingOnExecutor() ) break;
	}

	const auto subscription { active.subscription };
	m_active.erase( id );
	m_stats->updateSession( id, {} );
	sessionChanged( id );

	if ( subscription )
	{
		subscriptionChanged( *subscription );
		m_subscription_wake.requestCancellation();
	}
}

static UrlImport readUrlImport( const std::string& url, const Json::Value& stored )
{
	network::NetworkContext::Request request { .url = url };
	for ( const auto& header : stored[ "headers" ] )
		addHeader( request, header[ 0 ].asString(), header[ 1 ].asString() );

	return { std::move( request ), stored[ "filename" ].asString(), stored[ "metadata" ] };
}

SessionEntry ServerDownloadSessions::makeEntry(
	const std::shared_ptr< Session >& session,
	db::PendingDownloadWork work )
{
	sessionChanged( work.session, work.id );
	std::optional< UrlImport > url_import;
	if ( !work.url_import.isNull() ) url_import = readUrlImport( work.url, work.url_import );

	auto queued { url_import ? std::make_shared< QueuedImport >() : nullptr };
	if ( queued )
	{
		const std::lock_guard lock { m_imports_mutex };
		m_imports.insert_or_assign( work.id, queued );
	}

	auto release { folly::makeGuard(
		[ this, item = work.id, queued ]
		{
			if ( !queued ) return;

			queued->settle( { .state = ImportState::canceled } );
			const std::lock_guard lock { m_imports_mutex };
			const auto tracked { m_imports.find( item ) };
			if ( tracked != m_imports.end() && tracked->second == queued ) m_imports.erase( tracked );
		} ) };

	const auto source { work.parent && !url_import ? Session::Source::follow : Session::Source::root };
	const auto active { m_active.find( work.session ) };
	const bool subscription_check { active != m_active.end() && active->second.subscription_check };
	const auto stage { std::make_shared< std::atomic< const char* > >( "routing" ) };
	std::shared_ptr< DeferredWork > deferred;
	std::shared_ptr< ParserAuthorization > authorization;
	if ( !url_import )
	{
		const auto parser { work.generator ? work.generator->parser : m_downloader.identify( work.url ).parser };
		if ( const auto oauth { m_downloader.oauthFor( parser ) } )
		{
			const bool enabled { oauthEnabled( parser, *oauth ) };
			authorization = std::make_shared< ParserAuthorization >( ParserAuthorization {
				parser, oauth->credentials_host, {}, enabled } );
			if ( enabled )
				deferred = std::make_shared< DeferredWork >( DeferredWork {
					work,
					active == m_active.end() ? std::nullopt : active->second.subscription,
					subscription_check,
					active == m_active.end() ? std::nullopt : active->second.subscription_run,
					parser,
				} );
		}
	}

	auto progress { downloadProgress( work.session, work.id ) };
	std::optional< ParserSubscriptionRun > run;
	if ( work.generator && !work.parent && active != m_active.end() && active->second.subscription_run )
	{
		const auto& current { *active->second.subscription_run };
		if ( work.id == current.root_item ) run = ParserSubscriptionRun { subscription_check, current.last_run };
	}

	auto host { createServerParserHost(
		m_db,
		m_values,
		work.session,
		work.id,
		[ this, session = std::weak_ptr { session }, id = work.session, parent = work.id ](
			std::string child, Json::Value tags )
		{ return follow( session, id, parent, std::move( child ), std::move( tags ) ); },
		[ this, session = std::weak_ptr { session }, id = work.session, parent = work.id ](
			std::string child, Json::Value tags, Json::Value url_import )
		{ return queueImport( session, id, parent, std::move( child ), std::move( tags ), std::move( url_import ) ); },
		std::move( work.tags ),
		run,
		active == m_active.end() ? std::nullopt : active->second.subscription,
		[ this ]( SubscriptionID id ) { return subscriptionRecordLinked( id ); },
		[ stage, progress = std::move( progress ) ]( const std::string_view type, Json::Value data )
		{
			if ( type == "item.parsing" ) stage->store( "parsing", std::memory_order_relaxed );
			if ( type == "item.importing" ) stage->store( "importing", std::memory_order_relaxed );
			if ( type == "item.request.started" && data[ "file_download" ].asBool() )
				stage->store( "downloading", std::memory_order_relaxed );
			progress( type, std::move( data ) );
		},
		authorization ) };
	std::string operation;
	if ( work.generator )
		operation = generatorKey( work.generator->parser, work.generator->generator );
	else if ( url_import )
		operation = "file import";
	else
		operation = source == Session::Source::follow ? "followed URL" : "submitted URL";

	const auto kind { url_import ? "file_import" : work.generator ? "generator" : "url" };
	auto spellings { helpers::urlSpellings( work.url ) };
	std::optional< std::string > canonical;
	if ( !work.url.empty() )
		if ( auto url { helpers::canonicalizeUrl( work.url ) }; url ) canonical = std::move( *url );
	Session::Completion complete {
		[ this,
		  id = work.session,
		  entry = work.id,
		  canonical,
		  queued,
		  release = std::move( release ),
		  stage,
		  deferred,
		  authorization,
		  operation = std::move( operation ) ]( folly::Try< bool > result ) -> runtime::Task<>
		{
			if ( deferred && result.hasException()
		         && result.exception().is_compatible_with< OAuthAuthorizationRequired >() )
			{
				auto& state { m_oauth.at( deferred->parser ) };
				if ( state.access_token == authorization->access_token )
				{
					state.access_token.clear();
					state.retry_at = std::chrono::steady_clock::now() + std::chrono::seconds { 5 };
				}
				co_await db::requeueDownloadWork( m_db, id, entry );
				if ( !m_stopping ) deferAuthorization( *deferred );
				co_return;
			}
			co_await finish(
				id,
				entry,
				canonical,
				queued,
				operation,
				stage->load( std::memory_order_relaxed ),
				std::move( result ) );
		}
	};
	return {
		.url = std::move( work.url ),
		.host = std::move( host ),
		.complete = std::move( complete ),
		.source = source,
		.generator = std::move( work.generator ),
		.start =
			[ this,
			  session_id = work.session,
			  item_id = work.id,
			  parent = work.parent,
			  canonical = std::move( canonical ),
			  spellings = std::move( spellings ),
			  kind,
			  stage,
			  deferred,
			  authorization,
			  queued ]() -> runtime::Task< bool >
		{
			if ( deferred )
			{
				const auto token { co_await folly::coro::co_awaitTry( oauthAccessToken( deferred->parser ) ) };
				if ( m_stopping ) co_return false;
				if ( token.hasException() || token.value().empty() )
				{
					deferAuthorization( *deferred );
					co_return false;
				}
				authorization->access_token = token.value();
			}
			stage->store( "starting", std::memory_order_relaxed );
			const auto start { co_await db::startDownloadWork( m_db, session_id, item_id, spellings ) };
			sessionChanged( session_id, item_id );

			if ( start == db::DownloadWorkStart::skipped )
			{
				if ( queued ) queued->settle( { .state = ImportState::skipped } );

				Json::Value data;
				data[ "status" ] = "skipped";
				notifyProgress( downloadProgress( session_id, item_id ), "item.finished", std::move( data ) );
			}

			if ( start == db::DownloadWorkStart::resume_metadata )
			{
				stage->store( "importing", std::memory_order_relaxed );
				co_await resumeImportMetadata( m_db, item_id );
				// A queued import has only one file. A parser may have more work to do.
				if ( queued )
				{
					co_await finish(
						session_id,
						item_id,
						canonical,
						queued,
						"file import",
						"importing",
						folly::Try< bool > { true } );
					co_return false;
				}
			}
			else if ( start != db::DownloadWorkStart::started )
				co_return false;

			stage->store( queued ? "downloading" : "routing", std::memory_order_relaxed );
			Json::Value data;
			data[ "kind" ] = kind;
			if ( parent ) data[ "parent_id" ] = *parent;
			notifyProgress( downloadProgress( session_id, item_id ), "item.started", std::move( data ) );
			co_return true;
		},
		.url_import = std::move( url_import ),
		.item_id = work.id,
		.queued = queued
	};
}

runtime::Task<> ServerDownloadSessions::follow(
	std::weak_ptr< Session > session,
	const DownloadSessionID id,
	const SessionUrlID parent,
	std::string url,
	Json::Value tags )
{
	auto active { session.lock() };
	if ( !active ) throw std::logic_error { "The download session has ended" };

	auto child { co_await db::addFollowedDownloadUrl(
		m_db, id, parent, std::move( url ), std::move( tags ), Json::Value {}, m_discard_seen_follows ) };
	if ( !child ) co_return;

	itemsAdded( std::span { &*child, 1 } );
	co_await active->enqueue( makeEntry( active, std::move( *child ) ) );
}

runtime::Task< std::shared_ptr< QueuedImport > > ServerDownloadSessions::queueImport(
	std::weak_ptr< Session > session,
	const DownloadSessionID id,
	const SessionUrlID parent,
	std::string url,
	Json::Value tags,
	Json::Value url_import )
{
	auto active { session.lock() };
	if ( !active ) throw std::logic_error { "The download session has ended" };

	auto child { co_await db::addFollowedDownloadUrl( m_db, id, parent, url, std::move( tags ), url_import ) };
	if ( child )
	{
		itemsAdded( std::span { &*child, 1 } );
		auto entry { makeEntry( active, std::move( *child ) ) };
		auto queued { entry.queued };
		co_await active->enqueue( std::move( entry ) );
		co_return queued;
	}

	auto existing { co_await db::followedUrlImport( m_db, parent, url, url_import ) };
	if ( existing )
	{
		const std::lock_guard lock { m_imports_mutex };
		if ( const auto tracked { m_imports.find( existing->id ) }; tracked != m_imports.end() )
			co_return tracked->second;
	}

	const bool unfinished_at_lookup { existing && ( existing->status == "pending" || existing->status == "active" ) };
	if ( unfinished_at_lookup ) existing = co_await db::followedUrlImport( m_db, parent, std::move( url ), url_import );

	if ( !existing ) co_return QueuedImport::settled( { .state = ImportState::canceled } );

	const auto& status { existing->status };
	const auto state {
		status == "completed"    ? ImportState::completed :
		status == "skipped"      ? ImportState::skipped :
		status == "failed_error" ? ImportState::failed :
								   ImportState::canceled
	};
	auto error { state == ImportState::failed ? std::move( existing->error_message ) : std::nullopt };
	co_return QueuedImport::settled( { .state = state, .error = std::move( error ) } );
}

runtime::Task<> ServerDownloadSessions::finish(
	const DownloadSessionID session,
	const SessionUrlID item,
	const std::optional< std::string >& canonical_url,
	std::shared_ptr< QueuedImport > queued,
	const std::string_view operation,
	const std::string_view stage,
	folly::Try< bool > result )
{
	try
	{
		if ( m_stopping && queued && result.hasException()
		     && result.exception().is_compatible_with< folly::OperationCancelled >() )
		{
			co_await db::requeueDownloadWork( m_db, session, item );
			sessionChanged( session, item );
			Json::Value data;
			data[ "status" ] = "pending";
			notifyProgress( downloadProgress( session, item ), "item.finished", std::move( data ) );
			co_return;
		}

		const bool previously_deleted {
			result.hasException() && result.exception().is_compatible_with< PreviouslyDeletedFile >()
		};
		auto outcome { db::DownloadWorkOutcome::completed };
		std::optional< std::string > error;
		std::optional< std::string > unavailable_reason;
		if ( previously_deleted )
		{
			outcome = db::DownloadWorkOutcome::skipped;
			log::debug( "Skipping previously deleted file in session {} item {}", session, item );
		}
		else if ( result.hasException() )
		{
			if ( const auto* unavailable { result.exception().get_exception< UnavailableError >() } )
			{
				outcome = db::DownloadWorkOutcome::unavailable;
				unavailable_reason = redactUrls( unavailable->what() ).value_or( unavailable->what() );
			}
			else
				error = result.exception().what().toStdString();
		}
		else if ( !result.value() )
		{
			outcome = db::DownloadWorkOutcome::skipped_unparsable;
			log::info( "Skipping session {} item {}: no parser handled the URL", session, item );
		}

		if ( error )
		{
			*error = std::format( "{}: {}", operation, *error );
			log::warn( "Download session {} work item {} failed: {}", session, item, *error );
		}

		const bool dead_subscription {
			result.hasException() && result.exception().is_compatible_with< DeadSubscriptionError >()
		};
		const auto saved { co_await db::finishDownloadWork(
			m_db, session, item, std::move( error ), canonical_url, outcome, dead_subscription, unavailable_reason ) };
		if ( saved )
		{
			sessionChanged( session, item );
			if ( queued )
			{
				const bool completed { outcome == db::DownloadWorkOutcome::completed };
				queued->settle(
					saved->error ?
						ImportStatus { .state = ImportState::failed, .error = saved->error } :
						ImportStatus { .state = completed ? ImportState::completed : ImportState::skipped } );
			}

			const auto progress { downloadProgress( session, item ) };
			if ( saved->error )
			{
				Json::Value details;
				details[ "stage" ] = std::string { stage };
				details[ "message" ] = *saved->error;
				notifyProgress( progress, "item.error", std::move( details ) );
			}
			Json::Value data;
			if ( !saved->error && unavailable_reason ) data[ "unavailable_reason" ] = *unavailable_reason;
			data[ "status" ] = saved->error ? "failed_error" : std::string { db::downloadWorkStatus( outcome ) };
			notifyProgress( progress, "item.finished", std::move( data ) );
		}
	}
	catch ( const std::exception& error )
	{
		log::error(
			"Saving result for download session {} work item {} ({}) failed: {}",
			session,
			item,
			operation,
			error.what() );
	}
}

runtime::Task<> ServerDownloadSessions::stopAdmission()
{
	m_stopping = true;
	m_oauth_cancellation.requestCancellation();
	m_subscription_wake.requestCancellation();
	for ( const auto& active : m_active | std::views::values ) active.session->stopStartingRoots();

	co_return;
}

void ServerDownloadSessions::stopAdmissionSync()
{
	folly::coro::co_withExecutor( m_executor, stopAdmission() ).start().get();
}

} // namespace idhan::downloader
