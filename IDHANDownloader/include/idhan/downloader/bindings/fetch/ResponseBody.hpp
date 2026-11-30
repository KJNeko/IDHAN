#pragma once

#include <folly/coro/Baton.h>
#include <folly/coro/Task.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ByteStreamSource.hpp"

namespace folly
{
class File;
}

namespace idhan
{
class FileIOUring;
}

namespace idhan::network
{

class ResponseBody : public js::fetch::ByteStreamSource, public std::enable_shared_from_this< ResponseBody >
{
	std::mutex m_mutex {};
	folly::coro::Baton m_ready {};
	folly::coro::Baton m_writer_ready {};
	std::vector< std::byte > m_memory {};
	std::vector< std::byte > m_staged {};
	std::shared_ptr< folly::File > m_file {};
	std::size_t m_read_offset {};
	std::size_t m_written {};
	std::size_t m_received {};
	std::string m_error {};
	bool m_spilling {};
	bool m_paused {};
	bool m_reader_waiting {};
	bool m_finished {};
	bool m_cancelled {};

	static folly::coro::Task<> spool(
		std::shared_ptr< ResponseBody > body,
		std::vector< std::byte > prefix,
		bool reserve_immediately );
	void spoolFailed( std::string error );
	void startSpool( std::vector< std::byte > prefix, bool reserve_immediately );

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
	[[nodiscard]] folly::coro::Task< FileIOUring > takeFile();
	void finish( std::string_view error = {} );
	void cancel() override;
};

} // namespace idhan::network
