#include "DownloaderStateFeed.hpp"

#include <simdjson.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "JsonText.hpp"
#include "downloadSession.hpp"
#include "idhan/http/response/ReflectedResponses.hpp"

namespace idhan::httpapi
{


struct SubscriptionGroupCounts
{
	std::int64_t total {};
	std::int64_t running {};
	std::int64_t queued {};
	std::int64_t failed {};
	std::int64_t dead {};
	std::int64_t disabled {};
	std::optional< std::int64_t > last_finished_at {};
};

struct SubscriptionGroupSummary
{
	SubscriptionGroupID id;
	std::string name;
	std::string generator;
	std::optional< std::string > site_id;
	bool enabled;
};

struct SubscriptionSummary
{
	SubscriptionID id;
	http::JsonDocument parameters;
	bool enabled;
	bool dead;
	bool active;
	bool pending;
	std::optional< DownloadSessionID > session_id;
	std::optional< std::int64_t > last_finished_at;
	std::optional< std::string > last_error;
};

struct SubscriptionGroupDetail
{
	SubscriptionGroupID id;
	std::string name;
	std::string generator;
	std::optional< std::string > site_id;
	std::int64_t interval_seconds;
	std::int32_t target_files_per_check;
	std::int32_t max_running;
	std::int64_t idle_seconds;
	std::optional< std::int64_t > idle_until;
	bool enabled;
	std::map< std::string, SubscriptionSummary > subscriptions;
	SubscriptionGroupCounts counts;
};

struct DownloadSessionSummary
{
	DownloadSessionID id;
	std::string name;
	bool is_subscription;
	bool active;
};

struct DownloadSessionDetail
{
	DownloadSessionID id;
	std::string name;
	bool is_subscription;
	bool active;
	std::int64_t pending;
	std::int64_t running;
	std::int64_t completed;
	std::int64_t failed;
	std::int64_t canceled;
	std::int64_t skipped;
};

struct SessionItemRecord
{
	std::optional< std::int64_t > imported_time;
	std::optional< bool > existing;
};

struct SessionItem
{
	SessionUrlID id;
	std::optional< SessionUrlID > parent_id;
	std::string status;
	std::int64_t created_at;
	std::optional< std::int64_t > finished_at;
	std::optional< std::string > error_message;
	std::optional< std::string > url;
	std::optional< http::JsonDocument > generator_invocation;
	std::map< std::string, SessionItemRecord > records;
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
};

struct StateTopic
{
	std::string_view type;
	std::string_view collection;
};

static constexpr StateTopic group_list_topic { "subscription_groups", "groups" };
static constexpr StateTopic group_topic { "subscription_group", "groups" };
static constexpr StateTopic session_list_topic { "download_sessions", "sessions" };
static constexpr StateTopic session_topic { "download_session", "sessions" };

template < typename T >
static std::string encode( const T& value )
{
	auto json { http::serializeJson( value ) };
	if ( !json ) throw std::runtime_error { "Could not serialize downloader state: " + json.error().message };

	return std::move( *json );
}

static void appendMember( std::string& body, const std::string_view key, const std::string_view value )
{
	if ( !body.empty() ) body += ',';

	body += jsonString( key );
	body += ':';
	body += value;
}

static std::string wrap( const std::string_view body )
{
	return std::format( "{{{}}}", body );
}

struct ObjectDiff
{
	std::string update;
	std::string remove;
};

static ObjectDiff diffObjects( const simdjson::dom::object before, const simdjson::dom::object after )
{
	ObjectDiff diff {};

	for ( const auto field : after )
	{
		simdjson::dom::element previous {};
		const bool existed { before.at_key( field.key ).get( previous ) == simdjson::SUCCESS };
		if ( !existed )
		{
			appendMember( diff.update, field.key, simdjson::minify( field.value ) );
			continue;
		}

		simdjson::dom::object previous_object {};
		simdjson::dom::object current_object {};
		const bool both_objects { previous.get( previous_object ) == simdjson::SUCCESS
			                      && field.value.get( current_object ) == simdjson::SUCCESS };
		if ( both_objects )
		{
			const auto nested { diffObjects( previous_object, current_object ) };
			if ( !nested.update.empty() ) appendMember( diff.update, field.key, wrap( nested.update ) );
			if ( !nested.remove.empty() ) appendMember( diff.remove, field.key, wrap( nested.remove ) );
			continue;
		}

		const auto current_json { simdjson::minify( field.value ) };
		if ( simdjson::minify( previous ) != current_json ) appendMember( diff.update, field.key, current_json );
	}

	for ( const auto field : before )
	{
		simdjson::dom::element current {};
		const bool kept { after.at_key( field.key ).get( current ) == simdjson::SUCCESS };
		if ( !kept ) appendMember( diff.remove, field.key, "null" );
	}

	return diff;
}

class StatePatch
{
	simdjson::dom::parser m_before_parser {};
	simdjson::dom::parser m_after_parser {};
	std::string m_update {};
	std::string m_remove {};

	static simdjson::dom::object parse( simdjson::dom::parser& parser, const std::string& json )
	{
		simdjson::dom::object object {};
		if ( parser.parse( json ).get( object ) != simdjson::SUCCESS )
			throw std::runtime_error { "Cached downloader state is not a JSON object" };

		return object;
	}

  public:

	void clear()
	{
		m_update.clear();
		m_remove.clear();
	}

	[[nodiscard]] bool empty() const { return m_update.empty() && m_remove.empty(); }

	void change( const std::string_view id, const std::string* before, const std::string* after )
	{
		if ( after == nullptr )
		{
			if ( before != nullptr ) appendMember( m_remove, id, "null" );
			return;
		}

		if ( before == nullptr )
		{
			appendMember( m_update, id, *after );
			return;
		}

		if ( *before == *after ) return;

		const auto diff { diffObjects( parse( m_before_parser, *before ), parse( m_after_parser, *after ) ) };
		if ( !diff.update.empty() ) appendMember( m_update, id, wrap( diff.update ) );
		if ( !diff.remove.empty() ) appendMember( m_remove, id, wrap( diff.remove ) );
	}

	void changeWithChild(
		const std::string_view id,
		const std::string* before,
		const std::string* after,
		const std::string_view child_key,
		const StatePatch& child )
	{
		if ( after == nullptr )
		{
			if ( before != nullptr ) appendMember( m_remove, id, "null" );
			return;
		}

		ObjectDiff diff {};
		if ( before == nullptr )
			diff = diffObjects( parse( m_before_parser, "{}" ), parse( m_after_parser, *after ) );
		else if ( *before != *after )
			diff = diffObjects( parse( m_before_parser, *before ), parse( m_after_parser, *after ) );

		if ( !child.m_update.empty() ) appendMember( diff.update, child_key, wrap( child.m_update ) );
		if ( !child.m_remove.empty() ) appendMember( diff.remove, child_key, wrap( child.m_remove ) );

		if ( !diff.update.empty() ) appendMember( m_update, id, wrap( diff.update ) );
		if ( !diff.remove.empty() ) appendMember( m_remove, id, wrap( diff.remove ) );
	}

	[[nodiscard]] std::string message( const StateTopic& topic ) const
	{
		std::string json { std::format(
			R"({{"type":{},"partial":true,{}:{{{}}})", jsonString( topic.type ), jsonString( topic.collection ), m_update ) };

		if ( !m_remove.empty() )
			json += std::format( R"(,"remove":{{{}:{{{}}}}})", jsonString( topic.collection ), m_remove );

		json += '}';
		return json;
	}
};

template < typename Id >
static std::string snapshot( const StateTopic& topic, const std::map< Id, std::string >& entries )
{
	std::string body {};
	for ( const auto& [ id, json ] : entries ) appendMember( body, std::to_string( id ), json );

	return std::format( R"({{"type":{},{}:{{{}}}}})", jsonString( topic.type ), jsonString( topic.collection ), body );
}

template < typename Id >
static std::string entrySnapshot( const StateTopic& topic, const Id id, const std::string& json )
{
	const auto collection { jsonString( topic.collection ) };
	const auto key { jsonString( std::to_string( id ) ) };

	return std::format(
		R"({{"type":{},"partial":true,"remove":{{{}:{{{}:null}}}},{}:{{{}:{}}}}})",
		jsonString( topic.type ),
		collection,
		key,
		collection,
		key,
		json );
}

template < typename Id, typename Visit >
static void forEachChange(
	const std::map< Id, std::string >& previous,
	const std::map< Id, std::string >& current,
	Visit visit )
{
	for ( const auto& [ id, json ] : previous )
		if ( !current.contains( id ) ) visit( id, &json, nullptr );

	for ( const auto& [ id, json ] : current )
	{
		const auto before { previous.find( id ) };
		visit( id, before == previous.end() ? nullptr : &before->second, &json );
	}
}

template < typename Id, typename Publish >
static void publishList(
	StatePatch& patch,
	const StateTopic& topic,
	const std::map< Id, std::string >& previous,
	const std::map< Id, std::string >& current,
	Publish publish )
{
	patch.clear();
	forEachChange(
		previous,
		current,
		[ &patch ]( const Id id, const std::string* before, const std::string* after )
		{ patch.change( std::to_string( id ), before, after ); } );

	if ( !patch.empty() ) publish( patch.message( topic ) );
}

template < typename Id, typename Publish >
static void publishEntry(
	StatePatch& patch,
	const StateTopic& topic,
	const Id id,
	const std::string* before,
	const std::string* after,
	Publish publish )
{
	patch.clear();
	patch.change( std::to_string( id ), before, after );
	if ( !patch.empty() ) publish( id, patch.message( topic ), after == nullptr );
}

template < typename Id, typename Publish >
static void publishEntries(
	StatePatch& patch,
	const StateTopic& topic,
	const std::map< Id, std::string >& previous,
	const std::map< Id, std::string >& current,
	Publish publish )
{
	forEachChange(
		previous,
		current,
		[ & ]( const Id id, const std::string* before, const std::string* after )
		{ publishEntry( patch, topic, id, before, after, publish ); } );
}

template < typename Id >
static std::string* findEntry( std::map< Id, std::string >& entries, const Id id )
{
	const auto entry { entries.find( id ) };
	return entry == entries.end() ? nullptr : &entry->second;
}

static std::string withItems( const std::string& detail, const SessionItems& items )
{
	std::string body {};
	for ( const auto& [ id, json ] : items ) appendMember( body, std::to_string( id ), json );

	const std::string_view fields { std::string_view { detail }.substr( 0, detail.size() - 1 ) };
	return std::format( "{},{}:{{{}}}}}", fields, jsonString( "items" ), body );
}

static runtime::Task< SessionItems > readItems(
	db::DBContext& db,
	const DownloadSessionID session,
	std::optional< std::vector< SessionUrlID > > ids )
{
	std::vector< db::DownloadSessionWorkStatus > rows {};
	if ( ids )
		rows = co_await db::downloadSessionItems( db, session, std::move( *ids ) );
	else
	{
		auto details { co_await db::downloadSessionDetails( db, session, true ) };
		if ( details && details->work ) rows = std::move( *details->work );
	}

	SessionItems items {};
	for ( auto& row : rows )
	{
		std::map< std::string, SessionItemRecord > records {};
		for ( const auto& record : row.record_ids )
			records.emplace(
				std::to_string( record.record_id ),
				SessionItemRecord { .imported_time = record.imported_time, .existing = record.existing } );

		std::optional< http::JsonDocument > generator {};
		if ( row.generator_json ) generator = http::JsonDocument { std::move( *row.generator_json ) };

		const SessionItem item { .id = row.id,
			                     .parent_id = row.parent_id,
			                     .status = std::move( row.status ),
			                     .created_at = row.created_at,
			                     .finished_at = row.finished_at,
			                     .error_message = std::move( row.error_message ),
			                     .url = std::move( row.url ),
			                     .generator_invocation = std::move( generator ),
			                     .records = std::move( records ) };
		items.emplace( row.id, encode( item ) );
	}

	co_return items;
}

DownloaderStateFeed::DownloaderStateFeed() :
  m_mutex {},
  m_subscriptions_stale { true },
  m_group_summaries {},
  m_groups {},
  m_runs {},
  m_sessions_stale { true },
  m_session_summaries {},
  m_sessions {},
  m_session_items {}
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

	std::map< SubscriptionGroupID, std::string > group_summaries {};
	std::map< SubscriptionGroupID, std::string > groups {};
	std::map< SubscriptionID, SubscriptionRunMarker > runs {};

	for ( auto& group : rows )
	{
		SubscriptionGroupCounts counts {};
		std::map< std::string, SubscriptionSummary > summaries {};

		for ( auto& item : group.items )
		{
			summaries.emplace(
				std::to_string( item.id ),
				SubscriptionSummary { .id = item.id,
			                          .parameters = std::move( item.parameters ),
			                          .enabled = item.enabled,
			                          .dead = item.dead,
			                          .active = item.active,
			                          .pending = item.pending,
			                          .session_id = item.session_id,
			                          .last_finished_at = item.last_finished_at,
			                          .last_error = item.last_error } );

			runs.emplace(
				item.id,
				SubscriptionRunMarker { .group_id = group.id,
			                            .active = item.active,
			                            .last_finished_at = item.last_finished_at,
			                            .last_error = item.last_error } );

			++counts.total;
			if ( item.active ) ++counts.running;
			if ( item.pending ) ++counts.queued;
			if ( item.last_error ) ++counts.failed;
			if ( item.dead ) ++counts.dead;
			if ( !item.enabled ) ++counts.disabled;
			if ( item.last_finished_at )
				counts.last_finished_at = std::max( counts.last_finished_at.value_or( 0 ), *item.last_finished_at );

		}

		const SubscriptionGroupSummary summary { .id = group.id,
			                                     .name = group.name,
			                                     .generator = group.generator,
			                                     .site_id = group.site_id,
			                                     .enabled = group.enabled };
		group_summaries.emplace( group.id, encode( summary ) );

		const SubscriptionGroupDetail detail { .id = group.id,
			                                   .name = std::move( group.name ),
			                                   .generator = std::move( group.generator ),
			                                   .site_id = std::move( group.site_id ),
			                                   .interval_seconds = group.interval_seconds,
			                                   .target_files_per_check = group.target_files_per_check,
			                                   .max_running = group.max_running,
			                                   .idle_seconds = group.idle_seconds,
			                                   .idle_until = group.idle_until,
			                                   .enabled = group.enabled,
			                                   .subscriptions = std::move( summaries ),
			                                   .counts = counts };
		groups.emplace( group.id, encode( detail ) );
	}

	auto& sessions { *EventSessions::global() };
	StatePatch patch {};

	publishList(
		patch,
		group_list_topic,
		m_group_summaries,
		group_summaries,
		[ &sessions ]( const std::string& json ) { sessions.publishGroupList( json ); } );

	publishEntries(
		patch,
		group_topic,
		m_groups,
		groups,
		[ &sessions ]( const SubscriptionGroupID id, const std::string& json, const bool removed )
		{ sessions.publishGroup( id, json, removed ); } );

	for ( const auto& [ id, run ] : runs )
	{
		const auto before { m_runs.find( id ) };
		if ( before == m_runs.end() ) continue;

		const auto& previous { before->second };
		const bool started { run.active && !previous.active };
		const bool stopped { !run.active && previous.active };
		const bool finished_again { run.last_finished_at != previous.last_finished_at };

		if ( started )
		{
			const SubscriptionStartedEvent event { .group_id = run.group_id, .subscription_id = id };
			sessions.publishGroup( run.group_id, encode( event ), false );
		}

		if ( stopped || finished_again )
		{
			const SubscriptionFinishedEvent event { .group_id = run.group_id,
				                                    .subscription_id = id,
				                                    .finished_at = run.last_finished_at,
				                                    .error = run.last_error };
			sessions.publishGroup( run.group_id, encode( event ), false );
		}
	}

	m_group_summaries = std::move( group_summaries );
	m_groups = std::move( groups );
	m_runs = std::move( runs );
}

runtime::Task<> DownloaderStateFeed::reloadSessions(
	db::DBContext& db,
	std::optional< std::vector< DownloadSessionID > > ids,
	SessionItemChanges changed_items,
	std::set< DownloadSessionID > reload_items )
{
	const bool full { !ids.has_value() };
	if ( full ) m_sessions_stale = false;

	std::vector< DownloaderSessionStatusResponse > rows {};
	try
	{
		rows = co_await sessionSnapshot( db, ids );
	}
	catch ( ... )
	{
		m_sessions_stale = true;
		throw;
	}

	std::map< DownloadSessionID, std::string > summaries {};
	std::map< DownloadSessionID, std::string > details {};

	for ( auto& row : rows )
	{
		const DownloadSessionSummary summary {
			.id = row.id, .name = row.name, .is_subscription = row.is_subscription, .active = row.active
		};
		summaries.emplace( row.id, encode( summary ) );

		const DownloadSessionDetail detail { .id = row.id,
			                                 .name = std::move( row.name ),
			                                 .is_subscription = row.is_subscription,
			                                 .active = row.active,
			                                 .pending = row.pending,
			                                 .running = row.running,
			                                 .completed = row.completed,
			                                 .failed = row.failed,
			                                 .canceled = row.canceled,
			                                 .skipped = row.skipped };
		details.emplace( row.id, encode( detail ) );
	}

	std::vector< DownloadSessionID > touched {};
	if ( full )
	{
		for ( const auto id : m_sessions | std::views::keys ) touched.push_back( id );
		for ( const auto id : details | std::views::keys )
			if ( !m_sessions.contains( id ) ) touched.push_back( id );
	}
	else
		touched = *ids;

	const auto watched { EventSessions::global()->watchedSessions() };
	std::erase_if( m_session_items, [ &watched ]( const auto& entry ) { return !watched.contains( entry.first ); } );

	std::map< DownloadSessionID, SessionItems > fresh_items {};
	std::map< DownloadSessionID, std::vector< SessionUrlID > > partial_items {};
	for ( const auto id : touched )
	{
		const bool cached { m_session_items.contains( id ) };
		if ( !cached || !details.contains( id ) ) continue;

		const bool reload_all { full || reload_items.contains( id ) };
		if ( reload_all )
		{
			fresh_items.emplace( id, co_await readItems( db, id, std::nullopt ) );
			continue;
		}

		const auto changed { changed_items.find( id ) };
		if ( changed == changed_items.end() ) continue;

		std::vector< SessionUrlID > wanted { changed->second.begin(), changed->second.end() };
		fresh_items.emplace( id, co_await readItems( db, id, wanted ) );
		partial_items.emplace( id, std::move( wanted ) );
	}

	auto& sessions { *EventSessions::global() };
	StatePatch patch {};

	if ( full )
		publishList(
			patch,
			session_list_topic,
			m_session_summaries,
			summaries,
			[ &sessions ]( const std::string& json ) { sessions.publishSessionList( json ); } );
	else
	{
		patch.clear();
		for ( const auto id : touched )
			patch.change( std::to_string( id ), findEntry( m_session_summaries, id ), findEntry( summaries, id ) );
		if ( !patch.empty() ) sessions.publishSessionList( patch.message( session_list_topic ) );
	}

	StatePatch items_patch {};
	for ( const auto id : touched )
	{
		items_patch.clear();

		const auto cached { m_session_items.find( id ) };
		const auto fresh { fresh_items.find( id ) };
		if ( cached != m_session_items.end() && fresh != fresh_items.end() )
		{
			auto& cache { cached->second };
			const auto partial { partial_items.find( id ) };
			if ( partial == partial_items.end() )
			{
				forEachChange(
					cache,
					fresh->second,
					[ &items_patch ]( const SessionUrlID item, const std::string* before, const std::string* after )
					{ items_patch.change( std::to_string( item ), before, after ); } );
				cache = std::move( fresh->second );
			}
			else
			{
				for ( const auto item : partial->second )
				{
					auto* after { findEntry( fresh->second, item ) };
					items_patch.change( std::to_string( item ), findEntry( cache, item ), after );

					if ( after == nullptr )
						cache.erase( item );
					else
						cache.insert_or_assign( item, std::move( *after ) );
				}
			}
		}

		const auto* after { findEntry( details, id ) };
		patch.clear();
		patch.changeWithChild( std::to_string( id ), findEntry( m_sessions, id ), after, "items", items_patch );
		if ( !patch.empty() ) sessions.publishSession( id, patch.message( session_topic ), after == nullptr );

		if ( after == nullptr ) m_session_items.erase( id );
	}

	if ( full )
	{
		m_session_summaries = std::move( summaries );
		m_sessions = std::move( details );
		co_return;
	}

	for ( const auto id : touched )
	{
		auto* detail { findEntry( details, id ) };
		if ( detail == nullptr )
		{
			m_sessions.erase( id );
			m_session_summaries.erase( id );
			continue;
		}

		m_sessions.insert_or_assign( id, std::move( *detail ) );
		m_session_summaries.insert_or_assign( id, std::move( summaries.at( id ) ) );
	}
}

runtime::Task<> DownloaderStateFeed::refreshSubscriptions( db::DBContext& db )
{
	auto lock { co_await m_mutex.co_scoped_lock() };
	co_await reloadSubscriptions( db );
}

runtime::Task<> DownloaderStateFeed::refreshSessions(
	db::DBContext& db,
	std::vector< DownloadSessionID > ids,
	const bool replace,
	SessionItemChanges changed_items,
	std::set< DownloadSessionID > reload_items )
{
	auto lock { co_await m_mutex.co_scoped_lock() };

	const bool full { replace || m_sessions_stale };
	if ( full )
		co_await reloadSessions( db, std::nullopt, {}, {} );
	else
		co_await reloadSessions( db, std::move( ids ), std::move( changed_items ), std::move( reload_items ) );
}

runtime::Task<> DownloaderStateFeed::watchGroupList( db::DBContext& db, EventSessionState& state )
{
	auto lock { co_await m_mutex.co_scoped_lock() };
	if ( m_subscriptions_stale ) co_await reloadSubscriptions( db );

	state.watchGroupList( true );
	state.publishGroupList( snapshot( group_list_topic, m_group_summaries ) );
}

runtime::Task< bool > DownloaderStateFeed::watchGroup(
	db::DBContext& db,
	EventSessionState& state,
	const SubscriptionGroupID id )
{
	auto lock { co_await m_mutex.co_scoped_lock() };
	if ( m_subscriptions_stale ) co_await reloadSubscriptions( db );

	const auto group { m_groups.find( id ) };
	if ( group == m_groups.end() ) co_return false;

	state.watchGroup( id, true );
	state.publishGroup( id, entrySnapshot( group_topic, id, group->second ), false );
	co_return true;
}

runtime::Task<> DownloaderStateFeed::watchSessionList( db::DBContext& db, EventSessionState& state )
{
	auto lock { co_await m_mutex.co_scoped_lock() };
	if ( m_sessions_stale ) co_await reloadSessions( db, std::nullopt, {}, {} );

	state.watchSessionList( true );
	state.publishSessionList( snapshot( session_list_topic, m_session_summaries ) );
}

runtime::Task< bool > DownloaderStateFeed::watchSession(
	db::DBContext& db,
	EventSessionState& state,
	const DownloadSessionID id )
{
	auto lock { co_await m_mutex.co_scoped_lock() };
	if ( m_sessions_stale ) co_await reloadSessions( db, std::nullopt, {}, {} );

	const auto session { m_sessions.find( id ) };
	if ( session == m_sessions.end() ) co_return false;

	auto items { m_session_items.find( id ) };
	if ( items == m_session_items.end() )
		items = m_session_items.emplace( id, co_await readItems( db, id, std::nullopt ) ).first;

	state.watchSession( id, true );
	state.publishSession( id, entrySnapshot( session_topic, id, withItems( session->second, items->second ) ), false );
	co_return true;
}

} // namespace idhan::httpapi
