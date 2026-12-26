#pragma once

#include <folly/File.h>
#include <folly/coro/Task.h>
#include <folly/io/IOBuf.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "idhan/downloader/bindings/fetch/ReadableStream.hpp"

namespace idhan
{
class FileIOUring;
}

namespace idhan::js
{

class Blob
{
	std::shared_ptr< const FileIOUring > m_file {};
	std::shared_ptr< const folly::IOBuf > m_chunks {};
	std::size_t m_offset {};
	std::size_t m_length {};
	std::string m_type;

	Blob( const Blob& source, std::size_t offset, std::size_t length, std::string type );
	[[nodiscard]] std::shared_ptr< fetch::ByteStreamSource > source() const;

  public:

	Blob( FileIOUring file, std::string type );
	Blob( std::unique_ptr< folly::IOBuf > chunks, std::string type );

	[[nodiscard]] folly::coro::Task< folly::File > openFile() const;
	[[nodiscard]] std::unique_ptr< folly::IOBuf > memoryChunks() const;

	[[= Getter( "size" )]] std::int64_t size() const noexcept { return static_cast< std::int64_t >( m_length ); }

	[[= Getter( "type" )]] const std::string& type() const noexcept { return m_type; }

	[[= Method( "slice" )]] std::expected< std::shared_ptr< Blob >, JSException > slice(
		const JSObject& receiver,
		std::optional< JSValueHandle > start,
		std::optional< JSValueHandle > end,
		std::optional< std::string > content_type ) const;

	[[= Method( "stream" )]] std::shared_ptr< fetch::ReadableStream > stream() const;
	[[= Method( "arrayBuffer" )]] JSValueHandle arrayBuffer( const JSObject& receiver ) const;
	[[= Method( "text" )]] JSValueHandle text( const JSObject& receiver ) const;
};

} // namespace idhan::js
