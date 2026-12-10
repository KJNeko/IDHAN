#pragma once

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Weffc++"
#include <spdlog/common.h>
#pragma GCC diagnostic pop

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/http/websocket/WebSocket.hpp"
#include "idhan/runtime/Uuid.hpp"

namespace idhan::httpapi
{

using EventSessionKey = Uuid;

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

	std::optional< spdlog::level::level_enum > m_log_level;
	std::deque< SequencedEvent > m_logs;
	std::uint64_t m_logs_evicted_through;
	std::size_t m_log_capacity;

	bool m_watching_group_list;
	std::set< SubscriptionGroupID > m_watched_groups;
	bool m_watching_session_list;
	std::set< DownloadSessionID > m_watched_sessions;
	std::deque< SequencedEvent > m_states;
	std::uint64_t m_states_evicted_through;
	std::size_t m_state_capacity;

	void appendState( const std::string& json );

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

	void watchGroupList( bool watch );
	void watchGroup( SubscriptionGroupID id, bool watch );
	void watchSessionList( bool watch );
	void watchSession( DownloadSessionID id, bool watch );
	[[nodiscard]] bool watchesState() const;
	void collectWatchedSessions( std::set< DownloadSessionID >& sessions ) const;

	void publishGroupList( const std::string& json );
	void publishGroup( SubscriptionGroupID id, const std::string& json, bool removed );
	void publishSessionList( const std::string& json );
	void publishSession( DownloadSessionID id, const std::string& json, bool removed );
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

	[[nodiscard]] bool hasStateWatchers();
	[[nodiscard]] std::set< DownloadSessionID > watchedSessions();
	void publishGroupList( const std::string& json );
	void publishGroup( SubscriptionGroupID id, const std::string& json, bool removed );
	void publishSessionList( const std::string& json );
	void publishSession( DownloadSessionID id, const std::string& json, bool removed );
};

} // namespace idhan::httpapi
