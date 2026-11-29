#include "WritableStream.hpp"

#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unistd.h>
#include <utility>

#include "Blob.hpp"
#include "idhan/downloader/bindings/fetch/ByteStreamSource.hpp"
#include "idhan/downloader/bindings/fetch/StreamPromise.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::js
{

struct WritableStream::PipeSource
{
	std::shared_ptr< fetch::ReadableStream > stream {};
	std::shared_ptr< fetch::ByteStreamSource > source {};

	~PipeSource()
	{
		if ( source ) source->cancel();

		if ( stream ) stream->m_piping.store( false );
	}
};

WritableStream::WritableStream( folly::File file ) : m_file( std::move( file ) )
{}

void WritableStream::requireOpen() const
{
	if ( !m_file ) throw std::invalid_argument { "File writer is closed" };

	if ( m_failed ) throw std::invalid_argument { "A failed file writer must be aborted" };
}

void WritableStream::requireWritable() const
{
	requireOpen();
	if ( m_piped ) throw std::invalid_argument { "The pipe has closed the file writer" };
}

WritableStream::Transfer WritableStream::beginTransfer()
{
	std::unique_lock lock { m_mutex, std::try_to_lock };
	if ( !lock ) throw std::invalid_argument { "Await the pending file transfer first" };

	requireWritable();
	return { shared_from_this(), std::move( lock ) };
}

folly::coro::Task<> WritableStream::append( const std::vector< std::byte >& bytes )
{
	constexpr auto max_size { static_cast< std::size_t >( std::numeric_limits< off_t >::max() ) };
	if ( bytes.size() > max_size - m_size )
		throw std::overflow_error { "Temporary file exceeds the file offset range" };

	co_await IOUring::getInstance().write( static_cast< IOUring::NativeHandle >( m_file.fd() ), bytes, m_size );
	m_size += bytes.size();
}

folly::coro::Task<> WritableStream::writeChunk( Transfer transfer, std::vector< std::byte > bytes )
{
	auto lock { std::move( transfer.lock ) };
	auto& writer { *transfer.writer };
	writer.m_failed = true;
	co_await writer.append( bytes );
	writer.m_failed = false;
}

folly::coro::Task<> WritableStream::appendFrom( std::shared_ptr< fetch::ByteStreamSource > source )
{
	auto transfer { beginTransfer() };
	auto lock { std::move( transfer.lock ) };
	m_failed = true;
	for ( auto bytes = co_await source->read(); !bytes.empty(); bytes = co_await source->read() )
		co_await append( bytes );

	m_piped = true;
	m_failed = false;
}

JSValueHandle WritableStream::write( const JSValueHandle& bytes )
{
	auto transfer { beginTransfer() };
	const auto& context { bytes.context() };
	auto* ctx { context.get() };
	std::size_t offset {};
	std::size_t length {};
	const JSValueHandle buffer { context, JS_GetTypedArrayBuffer( ctx, bytes.get(), &offset, &length, nullptr ) };
	if ( buffer.isException() ) return JSValueHandle { context, JS_EXCEPTION };

	std::size_t buffer_size {};
	const auto* data { JS_GetArrayBuffer( ctx, &buffer_size, buffer.get() ) };
	if ( !data ) return JSValueHandle { context, JS_EXCEPTION };

	if ( offset > buffer_size )
		return JSValueHandle { context, JS_ThrowTypeError( ctx, "Typed array exceeds its backing buffer" ) };

	if ( length > buffer_size - offset )
		return JSValueHandle { context, JS_ThrowTypeError( ctx, "Typed array exceeds its backing buffer" ) };

	std::vector< std::byte > copy( length );
	if ( length != 0 ) std::memcpy( copy.data(), data + offset, length );

	return JSValueHandle { context, startPromise( ctx, writeChunk( std::move( transfer ), std::move( copy ) ), {} ) };
}

folly::coro::Task<> WritableStream::pipe( Transfer transfer, std::unique_ptr< PipeSource > source )
{
	auto lock { std::move( transfer.lock ) };
	auto input { std::move( source ) };
	auto& writer { *transfer.writer };
	writer.m_failed = true;
	while ( true )
	{
		auto bytes { co_await input->source->read() };
		if ( bytes.empty() ) break;

		co_await writer.append( bytes );
	}

	writer.m_piped = true;
	writer.m_failed = false;
	input->source.reset();
}

JSValueHandle WritableStream::pipeFrom( const JSObject& receiver, fetch::ReadableStream& stream )
{
	auto transfer { beginTransfer() };
	auto input { std::make_unique< PipeSource >() };
	const auto& context { receiver.context() };
	const auto runtime { IDHANJSRuntime::fromContext( context.get() ) };
	if ( !runtime->isAsync() )
		return fetch::rejectStreamPromise( receiver, "This JS runtime cannot run asynchronous native calls" );

	auto stream_owner { stream.shared_from_this() };
	input->source = stream.consume();
	if ( !input->source ) return fetch::rejectStreamPromise( receiver, "Stream is already used or locked" );

	input->stream = std::move( stream_owner );
	stream.m_piping.store( true );
	return JSValueHandle {
		context, startPromise( context.get(), pipe( std::move( transfer ), std::move( input ) ), {} )
	};
}

std::shared_ptr< Blob > WritableStream::finish()
{
	std::unique_lock lock { m_mutex, std::try_to_lock };
	if ( !lock ) throw std::invalid_argument { "Await the pending file transfer first" };

	requireOpen();
	FileIOUring file { m_file.release(), m_size };
	return std::make_shared< Blob >( std::move( file ), std::string {} );
}

static folly::coro::Task<> closeTemporaryFile( folly::File file )
{
	if ( !file ) co_return;

	auto& io { IOUring::getInstance() };
	const auto result { co_await io.closeFile( static_cast< IOUring::NativeHandle >( file.release() ) ) };
	if ( result < 0 ) throw std::system_error { -result, std::generic_category(), "Closing temporary parser file" };
}

JSValueHandle WritableStream::abort( const JSObject& receiver )
{
	std::unique_lock lock { m_mutex, std::try_to_lock };
	if ( !lock ) throw std::invalid_argument { "Await the pending file transfer first" };

	const auto& context { receiver.context() };
	return JSValueHandle { context, startPromise( context.get(), closeTemporaryFile( std::move( m_file ) ), {} ) };
}

} // namespace idhan::js
