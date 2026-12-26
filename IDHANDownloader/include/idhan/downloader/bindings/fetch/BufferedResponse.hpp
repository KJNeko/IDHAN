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

struct JsonText
{
	std::string text;
};

JSValue convertFromNative( JSContext* ctx, JsonText&& body );

[[nodiscard]] folly::coro::Task< JsonText > readJson( std::shared_ptr< ByteStreamSource > source );

struct Uint8ArrayBytes
{
	std::vector< std::byte > bytes;
};

JSValue convertFromNative( JSContext* ctx, Uint8ArrayBytes&& body );

[[nodiscard]] folly::coro::Task< Uint8ArrayBytes > readUint8Array( std::shared_ptr< ByteStreamSource > source );

[[nodiscard]] std::shared_ptr< ByteStreamSource > emptySource();

} // namespace idhan::js::fetch
