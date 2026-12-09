#include "EventSessions.hpp"

#include <functional>
#include <string_view>
#include <utility>

#include "logging/log.hpp"

namespace idhan::httpapi
{

std::size_t EventSessions::KeyHash::operator()( const EventSessionKey& key ) const noexcept
{
	const std::string_view bytes { reinterpret_cast< const char* >( key.bytes.data() ), key.bytes.size() };
	return std::hash< std::string_view > {}( bytes );
}

EventSessions& EventSessions::global()
{
	static EventSessions sessions {};
	return sessions;
}

void EventSessions::discardExpired( const std::chrono::steady_clock::time_point now )
{
	std::erase_if(
		m_sessions,
		[ now ]( const auto& item )
		{
			const auto& [ key, entry ] { item };
			const bool detached { !entry.socket.has_value() };
			const bool expired { detached && now - entry.detached_at >= resume_window };
			if ( expired ) log::debug( "events: session {} was not reclaimed and is lost", key.toString() );

			return expired;
		} );
}

EventSessionClaim EventSessions::claim(
	const http::WebSocket& socket,
	const std::optional< EventSessionKey >& requested )
{
	std::optional< http::WebSocket > replaced {};
	EventSessionClaim result {};

	{
		const std::lock_guard lock { m_mutex };
		discardExpired( std::chrono::steady_clock::now() );

		const auto existing { requested ? m_sessions.find( *requested ) : m_sessions.end() };
		if ( existing != m_sessions.end() )
		{
			auto& [ key, entry ] { *existing };
			replaced = std::exchange( entry.socket, socket );
			result = EventSessionClaim { .key = key, .state = entry.state, .resumed = true };
		}
		else
		{
			const auto key { socket.id() };
			auto state { std::make_shared< EventSessionState >() };
			m_sessions.insert_or_assign( key, Entry { .state = state, .socket = socket, .detached_at = {} } );
			result = EventSessionClaim { .key = key, .state = std::move( state ), .resumed = false };
		}
	}

	if ( replaced )
	{
		log::debug( "events: session {} taken over from socket {}", result.key.toString(), replaced->id().toString() );
		replaced->close( http::WebSocketCloseCode::policy_violation, "Session claimed by another connection" );
	}

	return result;
}

void EventSessions::release( const EventSessionKey& key, const http::WebSocket& socket )
{
	const std::lock_guard lock { m_mutex };
	const auto now { std::chrono::steady_clock::now() };

	const auto existing { m_sessions.find( key ) };
	const bool attached_here {
		existing != m_sessions.end() && existing->second.socket && existing->second.socket->id() == socket.id()
	};
	if ( attached_here )
	{
		existing->second.socket.reset();
		existing->second.detached_at = now;
	}

	discardExpired( now );
}

} // namespace idhan::httpapi
