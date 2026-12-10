#include "EventSessions.hpp"

#include <algorithm>
#include <format>
#include <functional>
#include <ranges>
#include <string_view>
#include <utility>

#include "Config.hpp"
#include "idhan/http/response/ReflectedResponses.hpp"
#include "logging/log.hpp"

namespace idhan::httpapi
{

struct ResyncEvent
{
	std::string type { "resync" };
	std::uint64_t seq;
};

static std::string withSeq( const std::uint64_t seq, const std::string& json )
{
	return std::format( R"({{"seq":{},{})", seq, std::string_view { json }.substr( 1 ) );
}

EventSessionState::EventSessionState(
	const http::WebSocket& socket,
	const std::size_t log_capacity,
	const std::size_t state_capacity ) :
  m_mutex {},
  m_socket { socket },
  m_detached_at {},
  m_live { false },
  m_last_seq { 0 },
  m_sent_through { 0 },
  m_log_level {},
  m_logs {},
  m_logs_evicted_through { 0 },
  m_log_capacity { log_capacity },
  m_watching_group_list { false },
  m_watched_groups {},
  m_watching_session_list { false },
  m_watched_sessions {},
  m_states {},
  m_states_evicted_through { 0 },
  m_state_capacity { state_capacity }
{}

std::optional< http::WebSocket > EventSessionState::attach( const http::WebSocket& socket )
{
	const std::lock_guard lock { m_mutex };
	m_live = false;
	return std::exchange( m_socket, socket );
}

bool EventSessionState::detach( const http::WebSocket& socket, const std::chrono::steady_clock::time_point now )
{
	const std::lock_guard lock { m_mutex };

	const bool attached_here { m_socket && m_socket->id() == socket.id() };
	if ( !attached_here ) return false;

	m_socket.reset();
	m_live = false;
	m_detached_at = now;
	return true;
}

bool EventSessionState::expired(
	const std::chrono::steady_clock::time_point now,
	const std::chrono::steady_clock::duration window ) const
{
	const std::lock_guard lock { m_mutex };
	return !m_socket && now - m_detached_at >= window;
}

void EventSessionState::resume( const std::optional< std::uint64_t > client_seq )
{
	const std::lock_guard lock { m_mutex };
	if ( !m_socket ) return;

	const auto from { client_seq.value_or( m_sent_through ) };
	const bool ahead_of_server { from > m_last_seq };
	const bool events_lost { from < m_logs_evicted_through || from < m_states_evicted_through };

	if ( ahead_of_server || events_lost )
	{
		const auto resync { http::serializeJson( ResyncEvent { .seq = m_last_seq } ) };
		if ( resync ) m_socket->sendText( *resync );
	}
	else
	{
		auto log { std::ranges::upper_bound( m_logs, from, {}, &SequencedEvent::seq ) };
		auto state { std::ranges::upper_bound( m_states, from, {}, &SequencedEvent::seq ) };
		while ( log != m_logs.end() || state != m_states.end() )
		{
			const bool log_first { state == m_states.end() || ( log != m_logs.end() && log->seq < state->seq ) };
			auto& next { log_first ? log : state };
			m_socket->sendText( next->text );
			++next;
		}
	}

	m_sent_through = m_last_seq;
	m_live = true;
}

bool EventSessionState::subscribeLogs( const http::WebSocket& socket, const spdlog::level::level_enum level )
{
	const std::lock_guard lock { m_mutex };

	const bool attached_here { m_socket && m_socket->id() == socket.id() };
	if ( !attached_here ) return false;

	const bool newly_subscribed { !m_log_level.has_value() };
	m_log_level = level;
	return newly_subscribed;
}

bool EventSessionState::unsubscribeLogs()
{
	const std::lock_guard lock { m_mutex };

	const bool was_subscribed { m_log_level.has_value() };
	m_log_level.reset();
	m_logs.clear();
	return was_subscribed;
}

void EventSessionState::publishLog( const EventLogLine& line )
{
	const std::lock_guard lock { m_mutex };

	const bool wanted { m_log_level && line.level >= *m_log_level };
	if ( !wanted ) return;

	const auto seq { ++m_last_seq };
	const auto& event { m_logs.emplace_back( SequencedEvent { .seq = seq, .text = withSeq( seq, *line.json ) } ) };

	if ( m_live )
	{
		m_socket->sendText( event.text );
		m_sent_through = seq;
	}

	if ( m_logs.size() > m_log_capacity )
	{
		m_logs_evicted_through = m_logs.front().seq;
		m_logs.pop_front();
	}
}

void EventSessionState::appendState( const std::string& json )
{
	const auto seq { ++m_last_seq };
	const auto& event { m_states.emplace_back( SequencedEvent { .seq = seq, .text = withSeq( seq, json ) } ) };

	if ( m_live )
	{
		m_socket->sendText( event.text );
		m_sent_through = seq;
	}

	if ( m_states.size() > m_state_capacity )
	{
		m_states_evicted_through = m_states.front().seq;
		m_states.pop_front();
	}
}

void EventSessionState::watchGroupList( const bool watch )
{
	const std::lock_guard lock { m_mutex };
	m_watching_group_list = watch;
}

void EventSessionState::watchGroup( const SubscriptionGroupID id, const bool watch )
{
	const std::lock_guard lock { m_mutex };
	if ( watch )
		m_watched_groups.insert( id );
	else
		m_watched_groups.erase( id );
}

void EventSessionState::watchSessionList( const bool watch )
{
	const std::lock_guard lock { m_mutex };
	m_watching_session_list = watch;
}

void EventSessionState::watchSession( const DownloadSessionID id, const bool watch )
{
	const std::lock_guard lock { m_mutex };
	if ( watch )
		m_watched_sessions.insert( id );
	else
		m_watched_sessions.erase( id );
}

bool EventSessionState::watchesState() const
{
	const std::lock_guard lock { m_mutex };

	const bool watches_subscriptions { m_watching_group_list || !m_watched_groups.empty() };
	const bool watches_sessions { m_watching_session_list || !m_watched_sessions.empty() };
	return watches_subscriptions || watches_sessions;
}

void EventSessionState::publishGroupList( const std::string& json )
{
	const std::lock_guard lock { m_mutex };
	if ( m_watching_group_list ) appendState( json );
}

void EventSessionState::publishGroup( const SubscriptionGroupID id, const std::string& json, const bool removed )
{
	const std::lock_guard lock { m_mutex };
	if ( !m_watched_groups.contains( id ) ) return;

	appendState( json );
	if ( removed ) m_watched_groups.erase( id );
}

void EventSessionState::collectWatchedSessions( std::set< DownloadSessionID >& sessions ) const
{
	const std::lock_guard lock { m_mutex };
	sessions.insert( m_watched_sessions.begin(), m_watched_sessions.end() );
}

void EventSessionState::publishSessionList( const std::string& json )
{
	const std::lock_guard lock { m_mutex };
	if ( m_watching_session_list ) appendState( json );
}

void EventSessionState::publishSession( const DownloadSessionID id, const std::string& json, const bool removed )
{
	const std::lock_guard lock { m_mutex };
	if ( !m_watched_sessions.contains( id ) ) return;

	appendState( json );
	if ( removed ) m_watched_sessions.erase( id );
}

std::size_t EventSessions::KeyHash::operator()( const EventSessionKey& key ) const noexcept
{
	const std::string_view bytes { reinterpret_cast< const char* >( key.bytes.data() ), key.bytes.size() };
	return std::hash< std::string_view > {}( bytes );
}

static void logLostSessions( const std::vector< EventSessionKey >& lost )
{
	for ( const auto& key : lost ) log::debug( "events: session {} was not reclaimed and is lost", key.toString() );
}

EventSessions::EventSessions( const std::size_t log_capacity, const std::size_t state_capacity ) :
  m_mutex {},
  m_sessions {},
  m_log_capacity { log_capacity },
  m_state_capacity { state_capacity },
  m_log_subscribers { 0 }
{}

const std::shared_ptr< EventSessions >& EventSessions::global()
{
	static const auto sessions { std::make_shared< EventSessions >(
		config::getSilentDefault< std::size_t >( "events", "log_buffer_lines", 100000 ),
		config::getSilentDefault< std::size_t >( "events", "state_buffer_events", 10000 ) ) };
	return sessions;
}

std::vector< EventSessionKey > EventSessions::discardExpired( const std::chrono::steady_clock::time_point now )
{
	std::vector< EventSessionKey > lost {};

	std::erase_if(
		m_sessions,
		[ this, now, &lost ]( const auto& item )
		{
			const auto& [ key, state ] { item };
			if ( !state->expired( now, resume_window ) ) return false;

			if ( state->unsubscribeLogs() ) m_log_subscribers.fetch_sub( 1 );
			lost.push_back( key );
			return true;
		} );

	return lost;
}

EventSessionClaim EventSessions::claim(
	const http::WebSocket& socket,
	const std::optional< EventSessionKey >& requested )
{
	std::optional< http::WebSocket > replaced {};
	std::vector< EventSessionKey > lost {};
	EventSessionClaim result {};

	{
		const std::lock_guard lock { m_mutex };
		lost = discardExpired( std::chrono::steady_clock::now() );

		const auto existing { requested ? m_sessions.find( *requested ) : m_sessions.end() };
		if ( existing != m_sessions.end() )
		{
			const auto& [ key, state ] { *existing };
			replaced = state->attach( socket );
			result = EventSessionClaim { .key = key, .state = state, .resumed = true };
		}
		else
		{
			const auto key { socket.id() };
			auto state { std::make_shared< EventSessionState >( socket, m_log_capacity, m_state_capacity ) };
			m_sessions.insert_or_assign( key, state );
			result = EventSessionClaim { .key = key, .state = std::move( state ), .resumed = false };
		}
	}

	logLostSessions( lost );

	if ( replaced )
	{
		log::debug( "events: session {} taken over from socket {}", result.key.toString(), replaced->id().toString() );
		replaced->close( http::WebSocketCloseCode::policy_violation, "Session claimed by another connection" );
	}

	return result;
}

void EventSessions::release( const EventSessionKey& key, const http::WebSocket& socket )
{
	std::vector< EventSessionKey > lost {};

	{
		const std::lock_guard lock { m_mutex };
		const auto now { std::chrono::steady_clock::now() };

		const auto existing { m_sessions.find( key ) };
		if ( existing != m_sessions.end() ) existing->second->detach( socket, now );

		lost = discardExpired( now );
	}

	logLostSessions( lost );
}

void EventSessions::subscribeLogs(
	EventSessionState& state,
	const http::WebSocket& socket,
	const spdlog::level::level_enum level )
{
	m_log_subscribers.fetch_add( 1 );

	const bool newly_subscribed { state.subscribeLogs( socket, level ) };
	if ( !newly_subscribed ) m_log_subscribers.fetch_sub( 1 );
}

void EventSessions::unsubscribeLogs( EventSessionState& state )
{
	if ( state.unsubscribeLogs() ) m_log_subscribers.fetch_sub( 1 );
}

bool EventSessions::hasLogSubscribers() const noexcept
{
	return m_log_subscribers.load() > 0;
}

std::vector< std::shared_ptr< EventSessionState > > EventSessions::sessions()
{
	const std::lock_guard lock { m_mutex };

	std::vector< std::shared_ptr< EventSessionState > > targets {};
	targets.reserve( m_sessions.size() );
	for ( const auto& state : m_sessions | std::views::values ) targets.push_back( state );

	return targets;
}

void EventSessions::publishLog( const EventLogLine& line )
{
	for ( const auto& state : sessions() ) state->publishLog( line );
}

bool EventSessions::hasStateWatchers()
{
	return std::ranges::any_of( sessions(), &EventSessionState::watchesState );
}

std::set< DownloadSessionID > EventSessions::watchedSessions()
{
	std::set< DownloadSessionID > watched {};
	for ( const auto& state : sessions() ) state->collectWatchedSessions( watched );
	return watched;
}

void EventSessions::publishGroupList( const std::string& json )
{
	for ( const auto& state : sessions() ) state->publishGroupList( json );
}

void EventSessions::publishGroup( const SubscriptionGroupID id, const std::string& json, const bool removed )
{
	for ( const auto& state : sessions() ) state->publishGroup( id, json, removed );
}

void EventSessions::publishSessionList( const std::string& json )
{
	for ( const auto& state : sessions() ) state->publishSessionList( json );
}

void EventSessions::publishSession( const DownloadSessionID id, const std::string& json, const bool removed )
{
	for ( const auto& state : sessions() ) state->publishSession( id, json, removed );
}

} // namespace idhan::httpapi
