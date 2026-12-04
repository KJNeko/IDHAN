#pragma once

#include <folly/coro/Task.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "idhan/downloader/bindings/conversions/BufferSource.hpp"

namespace idhan::js::fetch
{

class ByteStreamSource;

[[nodiscard]] folly::coro::Task< std::string > readResponseText( std::shared_ptr< ByteStreamSource > source );

[[nodiscard]] folly::coro::Task< std::vector< std::byte > > readResponseBytes(
	std::shared_ptr< ByteStreamSource > source );

[[nodiscard]] folly::coro::Task< ArrayBufferBytes > readArrayBuffer( std::shared_ptr< ByteStreamSource > source );

} // namespace idhan::js::fetch
