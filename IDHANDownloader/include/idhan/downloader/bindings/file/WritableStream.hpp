#pragma once

#include <folly/File.h>
#include <folly/coro/Mutex.h>
#include <folly/coro/Task.h>

#include <cstddef>
#include <memory>
#include <mutex>
#include <vector>

#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"

namespace idhan::js
{

class Blob;
class JSObject;

namespace fetch
{
class ByteStreamSource;
class ReadableStream;
}

class WritableStream final : public std::enable_shared_from_this< WritableStream >
{
	struct Transfer
	{
		std::shared_ptr< WritableStream > writer;
		std::unique_lock< folly::coro::Mutex > lock;
	};
	struct PipeSource;

	folly::File m_file;
	std::size_t m_size {};
	bool m_failed {};
	bool m_piped {};
	folly::coro::Mutex m_mutex {};

	void requireWritable() const;
	void requireOpen() const;
	[[nodiscard]] Transfer beginTransfer();
	folly::coro::Task<> append( const std::vector< std::byte >& bytes );
	static folly::coro::Task<> writeChunk( Transfer transfer, std::vector< std::byte > bytes );
	static folly::coro::Task<> pipe( Transfer transfer, std::unique_ptr< PipeSource > source );

  public:

	explicit WritableStream( folly::File file );

	[[= Method( "write" )]] JSValueHandle write( const JSValueHandle& bytes );
	std::shared_ptr< Blob > finish();
	folly::coro::Task<> appendFrom( std::shared_ptr< fetch::ByteStreamSource > source );
	[[= Method( "abort" )]] JSValueHandle abort( const JSObject& receiver );
	JSValueHandle pipeFrom( const JSObject& receiver, fetch::ReadableStream& stream );
};

} // namespace idhan::js
