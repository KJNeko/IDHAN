#pragma once

#include <folly/coro/Baton.h>
#include <folly/coro/Task.h>

#include <cstddef>
#include <functional>
#include <mutex>
#include <span>
#include <string_view>
#include <vector>

#include "ByteStreamSource.hpp"

namespace idhan::network
{

class ResponseBody : public js::fetch::ByteStreamSource
{
	std::mutex m_mutex {};
	folly::coro::Baton m_ready {};
	std::vector< std::byte > m_queue {};
	std::string_view m_error {};
	bool m_paused {};
	bool m_finished {};

  public:

	enum class PushResult
	{
		accepted,
		full,
		closed
	};

	std::function< void() > resume {};
	std::function< void() > abort {};

	PushResult push( std::span< const std::byte > bytes );
	folly::coro::Task< std::vector< std::byte > > read() override;
	void finish( std::string_view error = {} );
	void cancel() override;
};

} // namespace idhan::network
