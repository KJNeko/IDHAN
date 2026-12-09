#pragma once

#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

#include "idhan/http/websocket/WebSocket.hpp"
#include "idhan/runtime/Uuid.hpp"

namespace idhan::httpapi
{

using EventSessionKey = Uuid;

struct EventSessionState
{};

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

	struct Entry
	{
		std::shared_ptr< EventSessionState > state;
		std::optional< http::WebSocket > socket;
		std::chrono::steady_clock::time_point detached_at;
	};

	std::mutex m_mutex {};
	std::unordered_map< EventSessionKey, Entry, KeyHash > m_sessions {};

	void discardExpired( std::chrono::steady_clock::time_point now );

  public:

	static constexpr std::chrono::minutes resume_window { 1 };

	static EventSessions& global();

	EventSessionClaim claim( const http::WebSocket& socket, const std::optional< EventSessionKey >& requested );
	void release( const EventSessionKey& key, const http::WebSocket& socket );
};

} // namespace idhan::httpapi
