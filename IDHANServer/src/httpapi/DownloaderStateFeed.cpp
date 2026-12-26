#include "DownloaderStateFeed.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "db/subscriptions.hpp"
#include "downloadSession.hpp"
#include "idhan/http/response/ReflectedResponses.hpp"

namespace idhan::httpapi
{

using SessionItemRows = std::vector< db::DownloadSessionWorkStatus >;

struct SessionCreatedEvent
{
	std::string type { "session_created" };
	DownloadSessionID session_id;
	std::string name;
	bool is_subscription;
};

struct SessionRenamedEvent
{
	std::string type { "session_renamed" };
	DownloadSessionID session_id;
	std::string name;
};

struct SessionRemovedEvent
{
	std::string type { "session_removed" };
	DownloadSessionID session_id;
};

struct SessionStateEvent
{
	std::string type { "session_state" };
	DownloadSessionID session_id;
	bool active;
};

struct SessionCountsEvent
{
	std::string type { "session_counts" };
	DownloadSessionID session_id;
	SessionCounts counts;
};

struct ItemAddedEvent
{
	std::string type { "item_added" };
	DownloadSessionID session_id;
	SessionUrlID item_id;
	std::optional< SessionUrlID > parent_id;
	std::int64_t created_at;
	std::optional< std::string > url;
	std::optional< http::JsonDocument > generator_invocation;
};

struct ItemStatusEvent
{
	std::string type { "item_status" };
	DownloadSessionID session_id;
	SessionUrlID item_id;
	std::string status;
	std::optional< std::int64_t > finished_at;
	std::optional< std::string > error_message;
	std::optional< std::string > unavailable_reason;
	bool error_silenced;
};

struct ItemRecord
{
	std::optional< std::int64_t > imported_time;
	std::optional< bool > existing;
};

struct ItemRecordsEvent
{
	std::string type { "item_records" };
	DownloadSessionID session_id;
	SessionUrlID item_id;
	std::map< std::string, ItemRecord > records;
};

struct GroupEvent
{
	std::string type;
	SubscriptionGroupID group_id;
	GroupSettings settings;
};

struct GroupRemovedEvent
{
	std::string type { "group_removed" };
	SubscriptionGroupID group_id;
};

struct GroupCountsEvent
{
	std::string type { "group_counts" };
	SubscriptionGroupID group_id;
	GroupCounts counts;
};

struct SubscriptionStateEvent
{
	std::string type { "subscription_state" };
	SubscriptionGroupID group_id;
	SubscriptionID subscription_id;
	http::JsonDocument parameters;
	bool enabled;
	bool dead;
	bool active;
	bool pending;
	std::optional< DownloadSessionID > session_id;
	std::optional< std::int64_t > last_finished_at;
	std::optional< std::string > last_error;
	std::optional< double > seconds_per_post;
	std::optional< std::int64_t > rate_post_count;
	std::optional< std::int64_t > rate_window_seconds;
	std::optional< std::int64_t > last_imported_count;
	//! The newest post seen, in unix seconds; a subscription dies when this is too long ago.
	std::optional< std::int64_t > latest_post_at;
	std::int64_t record_count;
	std::int64_t record_size_bytes;
	std::int64_t next_run_at;
};

struct SubscriptionRemovedEvent
{
	std::string type { "subscription_removed" };
	SubscriptionGroupID group_id;
	SubscriptionID subscription_id;
};

struct SubscriptionStartedEvent
{
	std::string type { "subscription_started" };
	SubscriptionGroupID group_id;
	SubscriptionID subscription_id;
};

struct SubscriptionFinishedEvent
{
	std::string type { "subscription_finished" };
	SubscriptionGroupID group_id;
	SubscriptionID subscription_id;
	std::optional< std::int64_t > finished_at;
	std::optional< std::string > error;
	std::optional< std::int64_t > imported_count;
};

template < typename T >
static std::string encode( const T& value )
{
	auto json { http::serializeJson( value ) };
	if ( !json ) throw std::runtime_error { "Could not serialize a downloader event: " + json.error().message };

	return std::move( *json );
}

static std::string subscriptionProgress( const db::SubscriptionProgress& progress )
{
	struct ProgressEvent
	{
		std::string type { "subscription_progress" };
		DownloadSessionID session_id;
		SubscriptionID subscription_id;
		SessionUrlID run_id;
		std::int64_t done;
		std::int64_t total;
		std::int64_t failed;
	};

	return encode(
		ProgressEvent {
			.session_id = progress.session_id,
			.subscription_id = progress.subscription_id,
			.run_id = progress.run_id,
			.done = progress.done,
			.total = progress.total,
			.failed = progress.failed } );
}

void DownloaderStateFeed::publishSubscriptionRecord(
	const DownloadSessionID session,
	const SubscriptionID subscription,
	const RecordID record )
{
	struct RecordsEvent
	{
		std::string type { "subscription_records_added" };
		DownloadSessionID session_id;
		SubscriptionID subscription_id;
		std::vector< RecordID > record_ids;
	};

	EventSessions::global()->publish(
		EventKind::subscription_records_added,
		session,
		[ & ]
		{
			return encode(
				RecordsEvent { .session_id = session, .subscription_id = subscription, .record_ids = { record } } );
		} );
}

static std::string sessionCreated( const DownloadSessionID id, const CachedSession& session )
{
	return encode(
		SessionCreatedEvent { .session_id = id, .name = session.name, .is_subscription = session.is_subscription } );
}

static std::string sessionState( const DownloadSessionID id, const CachedSession& session )
{
	return encode( SessionStateEvent { .session_id = id, .active = session.active } );
}

static std::string sessionCounts( const DownloadSessionID id, const CachedSession& session )
{
	return encode( SessionCountsEvent { .session_id = id, .counts = session.counts } );
}

static std::string itemAdded( const DownloadSessionID session, const db::DownloadSessionWorkStatus& row )
{
	std::optional< http::JsonDocument > generator {};
	if ( row.generator_json ) generator = http::JsonDocument { *row.generator_json };

	return encode(
		ItemAddedEvent {
			.session_id = session,
			.item_id = row.id,
			.parent_id = row.parent_id,
			.created_at = row.created_at,
			.url = row.url,
			.generator_invocation = std::move( generator ) } );
}

static std::string itemStatus( const DownloadSessionID session, const db::DownloadSessionWorkStatus& row )
{
	return encode(
		ItemStatusEvent {
			.session_id = session,
			.item_id = row.id,
			.status = row.status,
			.finished_at = row.finished_at,
			.error_message = row.error_message,
			.unavailable_reason = row.unavailable_reason,
			.error_silenced = row.error_silenced } );
}

static std::optional< std::string > itemRecords(
	const DownloadSessionID session,
	const db::DownloadSessionWorkStatus& row )
{
	if ( row.record_ids.empty() ) return std::nullopt;

	std::map< std::string, ItemRecord > records {};
	for ( const auto& record : row.record_ids )
		records.emplace(
			std::to_string( record.record_id ),
			ItemRecord { .imported_time = record.imported_time, .existing = record.existing } );

	return encode( ItemRecordsEvent { .session_id = session, .item_id = row.id, .records = std::move( records ) } );
}

static std::string groupEvent( const std::string_view type, const SubscriptionGroupID id, const CachedGroup& group )
{
	return encode( GroupEvent { .type = std::string { type }, .group_id = id, .settings = group.settings } );
}

static std::string groupCounts( const SubscriptionGroupID id, const CachedGroup& group )
{
	return encode( GroupCountsEvent { .group_id = id, .counts = group.counts } );
}

static std::string subscriptionState(
	const SubscriptionGroupID group,
	const SubscriptionID id,
	const CachedSubscription& subscription )
{
	return encode(
		SubscriptionStateEvent {
			.group_id = group,
			.subscription_id = id,
			.parameters = http::JsonDocument { subscription.parameters },
			.enabled = subscription.enabled,
			.dead = subscription.dead,
			.active = subscription.active,
			.pending = subscription.pending,
			.session_id = subscription.session_id,
			.last_finished_at = subscription.last_finished_at,
			.last_error = subscription.last_error,
			.seconds_per_post = subscription.seconds_per_post,
			.rate_post_count = subscription.rate_post_count,
			.rate_window_seconds = subscription.rate_window_seconds,
			.last_imported_count = subscription.last_imported_count,
			.latest_post_at = subscription.latest_post_at,
			.record_count = subscription.record_count,
			.record_size_bytes = subscription.record_size_bytes,
			.next_run_at = subscription.next_run_at } );
}

static std::string workerStats( const Json::Value& stats )
{
	Json::Value event { stats };
	event[ "type" ] = "worker_stats";

	Json::StreamWriterBuilder writer {};
	writer[ "indentation" ] = "";
	return Json::writeString( writer, event );
}

static constexpr std::array item_kinds { EventKind::item_added, EventKind::item_status, EventKind::item_records };

static std::optional< std::string > itemEvent(
	const EventKind kind,
	const DownloadSessionID session,
	const db::DownloadSessionWorkStatus& row )
{
	if ( kind == EventKind::item_added ) return itemAdded( session, row );
	if ( kind == EventKind::item_status ) return itemStatus( session, row );
	if ( kind == EventKind::item_records ) return itemRecords( session, row );
	return std::nullopt;
}

static void appendEvent( std::string& events, const std::string& json )
{
	if ( !events.empty() ) events += ',';
	events += json;
}

static runtime::Task<> publishItems(
	db::DBContext& db,
	const DownloadSessionID session,
	const std::set< SessionUrlID >& added,
	const std::set< SessionUrlID >& changed )
{
	std::set< SessionUrlID > ids { added };
	ids.insert( changed.begin(), changed.end() );
	if ( ids.empty() ) co_return;

	auto& registry { *EventSessions::global() };
	std::vector< EventKind > wanted {};
	for ( const auto kind : item_kinds )
		if ( registry.wants( kind, session ) ) wanted.push_back( kind );
	if ( wanted.empty() ) co_return;

	const auto rows {
		co_await db::downloadSessionItems( db, session, std::vector< SessionUrlID > { ids.begin(), ids.end() } )
	};
	for ( const auto& row : rows )
		for ( const auto kind : wanted )
		{
			const bool new_item { added.contains( row.id ) };
			if ( kind == EventKind::item_added && !new_item ) continue;

			const auto event { itemEvent( kind, session, row ) };
			if ( event ) registry.publish( kind, session, [ &event ] { return *event; } );
		}
}

static void publishSessionChanges( const DownloadSessionID id, const CachedSession* before, const CachedSession& after )
{
	auto& registry { *EventSessions::global() };

	if ( before == nullptr )
	{
		registry.publish( EventKind::session_created, id, [ & ] { return sessionCreated( id, after ); } );
		registry.publish( EventKind::session_state, id, [ & ] { return sessionState( id, after ); } );
		registry.publish( EventKind::session_counts, id, [ & ] { return sessionCounts( id, after ); } );
		return;
	}

	if ( before->name != after.name )
		registry.publish(
			EventKind::session_renamed,
			id,
			[ & ] { return encode( SessionRenamedEvent { .session_id = id, .name = after.name } ); } );

	if ( before->active != after.active )
		registry.publish( EventKind::session_state, id, [ & ] { return sessionState( id, after ); } );

	if ( before->counts != after.counts )
		registry.publish( EventKind::session_counts, id, [ & ] { return sessionCounts( id, after ); } );
}

static void publishSubscriptionChanges(
	const SubscriptionGroupID group,
	const SubscriptionID id,
	const CachedSubscription* before,
	const CachedSubscription& after )
{
	auto& registry { *EventSessions::global() };

	const bool changed { before == nullptr || *before != after };
	if ( changed )
		registry.publish(
			EventKind::subscription_state, group, [ & ] { return subscriptionState( group, id, after ); } );

	if ( before == nullptr ) return;

	const bool started { after.active && !before->active };
	const bool stopped { !after.active && before->active };
	const bool finished_again { after.last_finished_at != before->last_finished_at };

	if ( started )
		registry.publish(
			EventKind::subscription_started,
			group,
			[ & ] { return encode( SubscriptionStartedEvent { .group_id = group, .subscription_id = id } ); } );

	if ( stopped || finished_again )
		registry.publish(
			EventKind::subscription_finished,
			group,
			[ & ]
			{
				const auto imported_count { finished_again ? after.last_imported_count : std::nullopt };
				return encode(
					SubscriptionFinishedEvent {
						.group_id = group,
						.subscription_id = id,
						.finished_at = after.last_finished_at,
						.error = after.last_error,
						.imported_count = imported_count } );
			} );
}

static void publishGroupChanges( const SubscriptionGroupID id, const CachedGroup* before, const CachedGroup& after )
{
	auto& registry { *EventSessions::global() };

	if ( before == nullptr )
	{
		registry.publish( EventKind::group_created, id, [ & ] { return groupEvent( "group_created", id, after ); } );
		registry.publish( EventKind::group_counts, id, [ & ] { return groupCounts( id, after ); } );
		for ( const auto& [ subscription_id, subscription ] : after.subscriptions )
			publishSubscriptionChanges( id, subscription_id, nullptr, subscription );
		return;
	}

	if ( before->settings != after.settings )
		registry.publish( EventKind::group_updated, id, [ & ] { return groupEvent( "group_updated", id, after ); } );

	if ( before->counts != after.counts )
		registry.publish( EventKind::group_counts, id, [ & ] { return groupCounts( id, after ); } );

	for ( const auto& subscription_id : before->subscriptions | std::views::keys )
	{
		if ( after.subscriptions.contains( subscription_id ) ) continue;

		const SubscriptionRemovedEvent removed { .group_id = id, .subscription_id = subscription_id };
		registry.publish( EventKind::subscription_removed, id, [ & ] { return encode( removed ); } );
	}

	for ( const auto& [ subscription_id, subscription ] : after.subscriptions )
	{
		const auto previous { before->subscriptions.find( subscription_id ) };
		const auto* previous_state { previous == before->subscriptions.end() ? nullptr : &previous->second };
		publishSubscriptionChanges( id, subscription_id, previous_state, subscription );
	}
}

static CachedGroup cacheGroup( SubscriptionGroupResponse& group )
{
	CachedGroup cached {
		.settings =
			GroupSettings {
				.name = std::move( group.name ),
				.generator = std::move( group.generator ),
				.site_id = std::move( group.site_id ),
				.interval_seconds = group.interval_seconds,
				.min_interval_seconds = group.min_interval_seconds,
				.max_interval_seconds = group.max_interval_seconds,
				.target_files_per_check = group.target_files_per_check,
				.max_running = group.max_running,
				.idle_seconds = group.idle_seconds,
				.death_post_count = group.death_post_count,
				.death_period_seconds = group.death_period_seconds,
				.idle_until = group.idle_until,
				.enabled = group.enabled },
		.counts = {},
		.subscriptions = {}
	};

	auto& counts { cached.counts };
	for ( auto& item : group.items )
	{
		++counts.total;
		if ( item.active ) ++counts.running;
		if ( item.pending ) ++counts.queued;
		if ( item.last_error ) ++counts.failed;
		if ( item.dead ) ++counts.dead;
		if ( !item.enabled ) ++counts.disabled;
		if ( item.last_finished_at )
			counts.last_finished_at = std::max( counts.last_finished_at.value_or( 0 ), *item.last_finished_at );

		cached.subscriptions.emplace(
			item.id,
			CachedSubscription {
				.parameters = std::move( item.parameters.text ),
				.enabled = item.enabled,
				.dead = item.dead,
				.active = item.active,
				.pending = item.pending,
				.session_id = item.session_id,
				.last_finished_at = item.last_finished_at,
				.last_error = std::move( item.last_error ),
				.seconds_per_post = item.seconds_per_post,
				.rate_post_count = item.rate_post_count,
				.rate_window_seconds = item.rate_window_seconds,
				.last_imported_count = item.last_imported_count,
				.latest_post_at = item.latest_post_at,
				.record_count = item.record_count,
				.record_size_bytes = item.record_size_bytes,
				.next_run_at = item.next_run_at } );
	}

	return cached;
}

DownloaderStateFeed::DownloaderStateFeed() :
  m_mutex {},
  m_subscriptions_stale { true },
  m_groups {},
  m_sessions_stale { true },
  m_sessions {},
  m_worker_mutex {},
  m_worker_stats {}
{}

DownloaderStateFeed& DownloaderStateFeed::global()
{
	static DownloaderStateFeed feed {};
	return feed;
}

void DownloaderStateFeed::invalidate() noexcept
{
	m_subscriptions_stale = true;
	m_sessions_stale = true;
}

runtime::Task<> DownloaderStateFeed::reloadSubscriptions( db::DBContext& db )
{
	m_subscriptions_stale = false;
	std::vector< SubscriptionGroupResponse > rows {};
	try
	{
		rows = co_await subscriptionSnapshot( db );
	}
	catch ( ... )
	{
		m_subscriptions_stale = true;
		throw;
	}

	std::map< SubscriptionGroupID, CachedGroup > groups {};
	for ( auto& row : rows ) groups.emplace( row.id, cacheGroup( row ) );

	auto& registry { *EventSessions::global() };
	for ( const auto id : m_groups | std::views::keys )
	{
		if ( groups.contains( id ) ) continue;

		registry.publish(
			EventKind::group_removed, id, [ id ] { return encode( GroupRemovedEvent { .group_id = id } ); } );
		registry.forgetScope( EventScope::group, id );
	}

	for ( const auto& [ id, group ] : groups )
	{
		const auto before { m_groups.find( id ) };
		publishGroupChanges( id, before == m_groups.end() ? nullptr : &before->second, group );
	}

	m_groups = std::move( groups );
}

runtime::Task<> DownloaderStateFeed::reloadSessions( db::DBContext& db, SessionChanges changes )
{
	const bool full { changes.replace || m_sessions_stale };
	if ( full ) m_sessions_stale = false;

	std::set< DownloadSessionID > ids { changes.sessions };
	for ( const auto id : changes.added_items | std::views::keys ) ids.insert( id );
	for ( const auto id : changes.changed_items | std::views::keys ) ids.insert( id );

	std::optional< std::vector< DownloadSessionID > > wanted {};
	if ( !full ) wanted = std::vector< DownloadSessionID > { ids.begin(), ids.end() };

	std::vector< DownloaderSessionStatusResponse > rows {};
	try
	{
		rows = co_await sessionSnapshot( db, std::move( wanted ) );
	}
	catch ( ... )
	{
		if ( full ) m_sessions_stale = true;
		throw;
	}

	std::map< DownloadSessionID, CachedSession > fresh {};
	for ( auto& row : rows )
		fresh.emplace(
			row.id,
			CachedSession {
				.name = std::move( row.name ),
				.is_subscription = row.is_subscription,
				.active = row.active,
				.counts = SessionCounts {
					.pending = row.pending,
					.running = row.running,
					.completed = row.completed,
					.failed = row.failed,
					.canceled = row.canceled,
					.skipped = row.skipped,
					.unavailable = row.unavailable,
					.unresolved = row.unresolved } } );

	if ( full )
	{
		for ( const auto id : m_sessions | std::views::keys ) ids.insert( id );
		for ( const auto id : fresh | std::views::keys ) ids.insert( id );
	}

	auto& registry { *EventSessions::global() };

	std::vector< DownloadSessionID > progress_sessions;
	for ( const auto id : ids )
	{
		const auto before { m_sessions.find( id ) };
		auto after { fresh.find( id ) };

		if ( after == fresh.end() )
		{
			if ( before == m_sessions.end() ) continue;

			registry.publish(
				EventKind::session_removed, id, [ id ] { return encode( SessionRemovedEvent { .session_id = id } ); } );
			registry.forgetScope( EventScope::session, id );
			m_sessions.erase( before );
			continue;
		}

		if ( after->second.is_subscription && after->second.active
		     && registry.wants( EventKind::subscription_progress, id ) )
			progress_sessions.push_back( id );

		publishSessionChanges( id, before == m_sessions.end() ? nullptr : &before->second, after->second );
		m_sessions.insert_or_assign( id, std::move( after->second ) );

		co_await publishItems( db, id, changes.added_items[ id ], changes.changed_items[ id ] );
	}

	const auto progress { co_await db::liveSubscriptionProgress( db, std::move( progress_sessions ) ) };
	for ( const auto& row : progress )
		registry.publish(
			EventKind::subscription_progress, row.session_id, [ & ] { return subscriptionProgress( row ); } );
}

runtime::Task<> DownloaderStateFeed::refreshSubscriptions( db::DBContext& db )
{
	auto lock { co_await m_mutex.co_scoped_lock() };
	co_await reloadSubscriptions( db );
}

runtime::Task<> DownloaderStateFeed::refreshSubscriptionTotals( db::DBContext& db, std::vector< SubscriptionID > ids )
{
	auto lock { co_await m_mutex.co_scoped_lock() };
	if ( m_subscriptions_stale )
	{
		co_await reloadSubscriptions( db );
		co_return;
	}

	// A session may link a record already in the subscription log. Use the same
	// distinct totals as the initial snapshot without reloading unrelated groups.
	const auto groups { co_await db::subscriptionStatus( db, false, std::move( ids ) ) };
	for ( const auto& group : groups )
	{
		const auto cached { m_groups.find( group.id ) };
		if ( cached == m_groups.end() ) continue;

		for ( const auto& item : group.items )
		{
			const auto found { cached->second.subscriptions.find( item.id ) };
			if ( found == cached->second.subscriptions.end() ) continue;

			auto& state { found->second };
			if ( state.record_count == item.record_count && state.record_size_bytes == item.record_size_bytes )
				continue;

			state.record_count = item.record_count;
			state.record_size_bytes = item.record_size_bytes;
			EventSessions::global()->publish(
				EventKind::subscription_state,
				group.id,
				[ & ] { return subscriptionState( group.id, item.id, state ); } );
		}
	}
}

runtime::Task<> DownloaderStateFeed::refreshSessions( db::DBContext& db, SessionChanges changes )
{
	auto lock { co_await m_mutex.co_scoped_lock() };
	co_await reloadSessions( db, std::move( changes ) );
}

void DownloaderStateFeed::publishWorkerStats( const Json::Value& stats )
{
	const std::lock_guard lock { m_worker_mutex };
	m_worker_stats = workerStats( stats );
	EventSessions::global()->publish( EventKind::worker_stats, std::nullopt, [ this ] { return m_worker_stats; } );
}

static bool hasScope( const std::set< EventTarget >& targets, const EventScope scope )
{
	return std::ranges::any_of(
		targets, [ scope ]( const EventTarget& target ) { return eventKindInfo( target.kind ).scope == scope; } );
}

runtime::Task< std::optional< std::string > > DownloaderStateFeed::subscribe(
	db::DBContext& db,
	EventSessionState& state,
	std::set< EventTarget > targets )
{
	auto lock { co_await m_mutex.co_scoped_lock() };

	if ( hasScope( targets, EventScope::session ) && m_sessions_stale )
		co_await reloadSessions( db, SessionChanges { .replace = true } );

	if ( hasScope( targets, EventScope::group ) && m_subscriptions_stale ) co_await reloadSubscriptions( db );

	for ( const auto& [ kind, id ] : targets )
	{
		if ( !id ) continue;

		const auto scope { eventKindInfo( kind ).scope };
		if ( scope == EventScope::session && !m_sessions.contains( *id ) )
			co_return std::format( "Download session {} does not exist", *id );

		if ( scope == EventScope::group && !m_groups.contains( *id ) )
			co_return std::format( "Subscription group {} does not exist", *id );
	}

	std::set< DownloadSessionID > item_sessions {};
	for ( const auto& [ kind, id ] : targets )
	{
		const bool item_event { std::ranges::contains( item_kinds, kind ) };
		if ( !item_event ) continue;

		if ( id )
		{
			item_sessions.insert( *id );
			continue;
		}

		for ( const auto& [ session_id, session ] : m_sessions )
			if ( session.active ) item_sessions.insert( session_id );
	}

	std::map< DownloadSessionID, SessionItemRows > items {};
	for ( const auto id : item_sessions )
		items.emplace( id, co_await db::downloadSessionItems( db, id, std::nullopt ) );

	std::string events {};
	for ( const auto& [ kind, id ] : targets )
	{
		const auto in_scope { [ &id ]( const Integer entity ) { return !id || *id == entity; } };

		switch ( kind )
		{
			case EventKind::session_created:
			case EventKind::session_state:
			case EventKind::session_counts:
				for ( const auto& [ session_id, session ] : m_sessions )
				{
					if ( !in_scope( session_id ) ) continue;

					if ( kind == EventKind::session_created )
						appendEvent( events, sessionCreated( session_id, session ) );
					if ( kind == EventKind::session_state ) appendEvent( events, sessionState( session_id, session ) );
					if ( kind == EventKind::session_counts )
						appendEvent( events, sessionCounts( session_id, session ) );
				}
				break;

			case EventKind::item_added:
			case EventKind::item_status:
			case EventKind::item_records:
				for ( const auto& [ session_id, rows ] : items )
				{
					if ( !in_scope( session_id ) ) continue;

					for ( const auto& row : rows )
					{
						const auto event { itemEvent( kind, session_id, row ) };
						if ( event ) appendEvent( events, *event );
					}
				}
				break;

			case EventKind::group_created:
			case EventKind::group_counts:
			case EventKind::subscription_state:
				for ( const auto& [ group_id, group ] : m_groups )
				{
					if ( !in_scope( group_id ) ) continue;

					if ( kind == EventKind::group_created )
						appendEvent( events, groupEvent( "group_created", group_id, group ) );
					if ( kind == EventKind::group_counts ) appendEvent( events, groupCounts( group_id, group ) );
					if ( kind != EventKind::subscription_state ) continue;

					for ( const auto& [ subscription_id, subscription ] : group.subscriptions )
						appendEvent( events, subscriptionState( group_id, subscription_id, subscription ) );
				}
				break;

			case EventKind::subscription_progress:
				{
					std::vector< DownloadSessionID > active;
					for ( const auto& [ session_id, session ] : m_sessions )
						if ( in_scope( session_id ) && session.is_subscription && session.active )
							active.push_back( session_id );

					const auto progress { co_await db::liveSubscriptionProgress( db, std::move( active ) ) };
					for ( const auto& row : progress ) appendEvent( events, subscriptionProgress( row ) );
					break;
				}

			// New links only. Historical records are available through the HTTP records endpoint.
			case EventKind::subscription_records_added:
			case EventKind::session_renamed:
			case EventKind::session_removed:
			case EventKind::group_updated:
			case EventKind::group_removed:
			case EventKind::subscription_removed:
			case EventKind::subscription_started:
			case EventKind::subscription_finished:
			case EventKind::worker_stats:
				break;
		}
	}

	const bool wants_worker_stats { targets.contains( EventTarget { .kind = EventKind::worker_stats, .id = {} } ) };
	std::unique_lock worker_lock { m_worker_mutex, std::defer_lock };
	if ( wants_worker_stats )
	{
		worker_lock.lock();
		if ( !m_worker_stats.empty() ) appendEvent( events, m_worker_stats );
	}

	state.subscribe( targets, std::format( R"({{"type":"snapshot","events":[{}]}})", events ) );
	co_return std::nullopt;
}

} // namespace idhan::httpapi
