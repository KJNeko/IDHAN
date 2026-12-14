#pragma once

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Weffc++"
#include <spdlog/common.h>
#pragma GCC diagnostic pop

#include <array>
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/http/websocket/WebSocket.hpp"
#include "idhan/runtime/Uuid.hpp"

namespace idhan::httpapi
{

using EventSessionKey = Uuid;

enum class EventKind : std::uint8_t
{
	session_created,
	session_renamed,
	session_removed,
	session_state,
	session_counts,
	item_added,
	item_status,
	item_records,
	group_created,
	group_updated,
	group_removed,
	group_counts,
	subscription_state,
	subscription_removed,
	subscription_started,
	subscription_finished,
	subscription_progress,
	subscription_records_added,
	worker_stats,
};

enum class EventScope : std::uint8_t
{
	session,
	group,
	global,
};

struct EventKindInfo
{
	EventKind kind;
	std::string_view name;
	EventScope scope;
};

inline constexpr auto event_kinds { std::to_array< EventKindInfo >( {
	{ EventKind::session_created, "session_created", EventScope::session },
	{ EventKind::session_renamed, "session_renamed", EventScope::session },
	{ EventKind::session_removed, "session_removed", EventScope::session },
	{ EventKind::session_state, "session_state", EventScope::session },
	{ EventKind::session_counts, "session_counts", EventScope::session },
	{ EventKind::item_added, "item_added", EventScope::session },
	{ EventKind::item_status, "item_status", EventScope::session },
	{ EventKind::item_records, "item_records", EventScope::session },
	{ EventKind::group_created, "group_created", EventScope::group },
	{ EventKind::group_updated, "group_updated", EventScope::group },
	{ EventKind::group_removed, "group_removed", EventScope::group },
	{ EventKind::group_counts, "group_counts", EventScope::group },
	{ EventKind::subscription_state, "subscription_state", EventScope::group },
	{ EventKind::subscription_removed, "subscription_removed", EventScope::group },
	{ EventKind::subscription_started, "subscription_started", EventScope::group },
	{ EventKind::subscription_finished, "subscription_finished", EventScope::group },
	{ EventKind::subscription_progress, "subscription_progress", EventScope::session },
	{ EventKind::subscription_records_added, "subscription_records_added", EventScope::session },
	{ EventKind::worker_stats, "worker_stats", EventScope::global },
} ) };

[[nodiscard]] constexpr const EventKindInfo& eventKindInfo( const EventKind kind )
{
	return event_kinds[ std::to_underlying( kind ) ];
}

[[nodiscard]] constexpr std::optional< EventKind > findEventKind( const std::string_view name )
{
	for ( const auto& info : event_kinds )
		if ( info.name == name ) return info.kind;

	return std::nullopt;
}

struct EventTarget
{
	EventKind kind;
	std::optional< Integer > id;

	auto operator<=>( const EventTarget& ) const = default;
};

struct EventLogLine
{
	spdlog::level::level_enum level;
	std::shared_ptr< const std::string > json;
};

struct SequencedEvent
{
	std::uint64_t seq;
	std::string text;
};

class EventSessionState
{
	mutable std::mutex m_mutex;
	std::optional< http::WebSocket > m_socket;
	std::chrono::steady_clock::time_point m_detached_at;

	bool m_live;
	std::uint64_t m_last_seq;
	std::uint64_t m_sent_through;

	std::uint64_t m_evicted_through;

	std::optional< spdlog::level::level_enum > m_log_level;
	std::deque< SequencedEvent > m_logs;
	std::size_t m_log_capacity;

	std::set< EventTarget > m_targets;
	std::deque< SequencedEvent > m_states;
	std::size_t m_state_capacity;

	void append( std::deque< SequencedEvent >& buffer, std::size_t capacity, const std::string& json );
	[[nodiscard]] bool targeted( EventKind kind, std::optional< Integer > id ) const;

  public:

	EventSessionState( const http::WebSocket& socket, std::size_t log_capacity, std::size_t state_capacity );

	std::optional< http::WebSocket > attach( const http::WebSocket& socket );
	bool detach( const http::WebSocket& socket, std::chrono::steady_clock::time_point now );
	[[nodiscard]] bool expired( std::chrono::steady_clock::time_point now, std::chrono::steady_clock::duration window )
		const;

	void resume( std::optional< std::uint64_t > client_seq );
	bool subscribeLogs( const http::WebSocket& socket, spdlog::level::level_enum level );
	bool unsubscribeLogs();
	void publishLog( const EventLogLine& line );

	void subscribe( const std::set< EventTarget >& targets, const std::string& snapshot );
	void unsubscribe( const std::set< EventTarget >& targets );
	[[nodiscard]] bool subscribed() const;
	[[nodiscard]] bool wants( EventKind kind, std::optional< Integer > id ) const;
	void publish( EventKind kind, std::optional< Integer > id, const std::string& json );
	void forgetScope( EventScope scope, Integer id );
};

struct EventSessionClaim
{
	EventSessionKey key;
	std::shared_ptr< EventSessionState > state;
	bool resumed;
};

class EventSessions
{
	struct KeyHash
	{
		std::size_t operator()( const EventSessionKey& key ) const noexcept;
	};

	std::mutex m_mutex;
	std::unordered_map< EventSessionKey, std::shared_ptr< EventSessionState >, KeyHash > m_sessions;
	std::size_t m_log_capacity;
	std::size_t m_state_capacity;
	std::atomic< std::size_t > m_log_subscribers;

	std::vector< EventSessionKey > discardExpired( std::chrono::steady_clock::time_point now );
	std::vector< std::shared_ptr< EventSessionState > > sessions();

  public:

	static constexpr std::chrono::minutes resume_window { 1 };

	EventSessions( std::size_t log_capacity, std::size_t state_capacity );

	static const std::shared_ptr< EventSessions >& global();

	EventSessionClaim claim( const http::WebSocket& socket, const std::optional< EventSessionKey >& requested );
	void release( const EventSessionKey& key, const http::WebSocket& socket );

	void subscribeLogs( EventSessionState& state, const http::WebSocket& socket, spdlog::level::level_enum level );
	void unsubscribeLogs( EventSessionState& state );

	[[nodiscard]] bool hasLogSubscribers() const noexcept;
	void publishLog( const EventLogLine& line );

	[[nodiscard]] bool hasEventSubscribers();
	[[nodiscard]] bool wants( EventKind kind, std::optional< Integer > id );
	void forgetScope( EventScope scope, Integer id );

	template < std::invocable Encode >
	void publish( const EventKind kind, const std::optional< Integer > id, Encode&& encode )
	{
		std::optional< std::string > json {};
		for ( const auto& state : sessions() )
		{
			if ( !state->wants( kind, id ) ) continue;

			if ( !json ) json = encode();
			state->publish( kind, id, *json );
		}
	}
};

} // namespace idhan::httpapi
