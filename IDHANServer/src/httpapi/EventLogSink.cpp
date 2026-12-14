#include "EventLogSink.hpp"

#include <folly/ScopeGuard.h>

#include <chrono>
#include <cstdint>
#include <utility>

#include "EventSessions.hpp"
#include "idhan/http/response/ReflectedResponses.hpp"

namespace idhan::httpapi
{

struct LogLineEvent
{
	std::string type { "log" };
	std::uint64_t time;
	std::string level;
	std::uint64_t thread;
	std::string message;
};

static thread_local bool publishing { false };

EventLogSink::EventLogSink( std::shared_ptr< EventSessions > sessions ) : m_sessions { std::move( sessions ) }
{}

void EventLogSink::log( const spdlog::details::log_msg& msg )
{
	if ( publishing || !m_sessions->hasLogSubscribers() ) return;

	publishing = true;
	const auto reset { folly::makeGuard( [] { publishing = false; } ) };

	const auto micros { std::chrono::duration_cast< std::chrono::microseconds >( msg.time.time_since_epoch() ) };
	const auto level { spdlog::level::to_string_view( msg.level ) };
	const LogLineEvent event {
		.time = static_cast< std::uint64_t >( micros.count() ),
		.level = std::string { level.data(), level.size() },
		.thread = static_cast< std::uint64_t >( msg.thread_id ),
		.message = std::string { msg.payload.data(), msg.payload.size() }
	};

	auto json { http::serializeJson( event ) };
	if ( !json ) return;

	m_sessions->publishLog(
		EventLogLine { .level = msg.level, .json = std::make_shared< const std::string >( std::move( *json ) ) } );
}

void EventLogSink::flush()
{}

void EventLogSink::set_pattern( [[maybe_unused]] const std::string& pattern )
{}

void EventLogSink::set_formatter( [[maybe_unused]] std::unique_ptr< spdlog::formatter > formatter )
{}

} // namespace idhan::httpapi
