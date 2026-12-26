#pragma once

#include <folly/coro/Task.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ByteStreamSource.hpp"
#include "idhan/downloader/bindings/file/Stream.hpp"

namespace idhan::js
{
class Blob;
}

namespace idhan::network
{

class ResponseBody final : public js::fetch::ByteStreamSource
{
	Stream m_stream;
	folly::coro::AsyncGenerator< std::unique_ptr< folly::IOBuf > > m_chunks;
	std::atomic_flag m_reading {};
	std::exception_ptr m_error {};
	bool m_consumed {};
	std::optional< std::chrono::system_clock::time_point > m_remote_time {};

	folly::coro::Task< std::unique_ptr< folly::IOBuf > > nextChunk();

  public:

	ResponseBody();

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
	[[nodiscard]] folly::coro::Task< std::shared_ptr< js::Blob > > takeBlob( std::string type );
	void finish(
		std::string_view error = {},
		std::optional< std::chrono::system_clock::time_point > remote_time = std::nullopt );

	[[nodiscard]] std::optional< std::chrono::system_clock::time_point > remoteTime() const noexcept
	{
		return m_remote_time;
	}

	void cancel() override;
};

} // namespace idhan::network
