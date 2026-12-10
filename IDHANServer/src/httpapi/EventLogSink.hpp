#pragma once

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Weffc++"
#include <spdlog/sinks/sink.h>
#pragma GCC diagnostic pop

#include <memory>
#include <string>

namespace idhan::httpapi
{
class EventSessions;

class EventLogSink final : public spdlog::sinks::sink
{
	std::shared_ptr< EventSessions > m_sessions;

  public:

	explicit EventLogSink( std::shared_ptr< EventSessions > sessions );

	void log( const spdlog::details::log_msg& msg ) override;
	void flush() override;
	void set_pattern( const std::string& pattern ) override;
	void set_formatter( std::unique_ptr< spdlog::formatter > formatter ) override;
};

} // namespace idhan::httpapi
