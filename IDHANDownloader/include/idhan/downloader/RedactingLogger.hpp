#pragma once

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Weffc++"
#include <spdlog/logger.h>
#pragma GCC diagnostic pop

#include <memory>
#include <string>

namespace idhan::downloader
{

//! Applies redactUrls to every message before any sink, including raw ring buffers, receives it.
class RedactingLogger final : public spdlog::logger
{
  public:

	using spdlog::logger::logger;

	[[nodiscard]] std::shared_ptr< spdlog::logger > clone( std::string logger_name ) override;

  protected:

	void sink_it_( const spdlog::details::log_msg& msg ) override;
};

} // namespace idhan::downloader
