#pragma once

#include <spdlog/sinks/base_sink.h>

#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "RunStatus.hpp"

namespace idhan::downloader::tester
{

class RunStatusSink final : public spdlog::sinks::base_sink< std::mutex >
{
	std::shared_ptr< RunStatus > m_status;

  public:

	explicit RunStatusSink( std::shared_ptr< RunStatus > status ) : m_status( std::move( status ) ) {}

  protected:

	void sink_it_( const spdlog::details::log_msg& message ) override
	{
		spdlog::memory_buf_t formatted;
		formatter_->format( message, formatted );
		m_status->log( message.level, std::string { formatted.data(), formatted.size() } );
	}

	void flush_() override {}
};

} // namespace idhan::downloader::tester
