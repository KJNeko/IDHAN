#pragma once

#include <folly/coro/AsyncGenerator.h>
#include <folly/io/IOBuf.h>

#include <cstddef>
#include <memory>
#include <span>
#include <string_view>

namespace idhan
{

class Stream
{
	struct StreamHead;

	std::shared_ptr< StreamHead > m_head;

	static folly::coro::AsyncGenerator< std::unique_ptr< folly::IOBuf > > readChunks(
		std::shared_ptr< StreamHead > head );

  public:

	explicit Stream( std::size_t chunk_size );
	~Stream();

	Stream( const Stream& ) = delete;
	Stream& operator=( const Stream& ) = delete;

	[[nodiscard]] bool push( std::span< const std::byte > bytes );
	[[nodiscard]] folly::coro::AsyncGenerator< std::unique_ptr< folly::IOBuf > > chunks() const;
	void finish( std::string_view error = {} );
	bool cancel();
	[[nodiscard]] bool cancelled() const;
};

} // namespace idhan
