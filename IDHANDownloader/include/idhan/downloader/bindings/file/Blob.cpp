#include "Blob.hpp"

#include <fcntl.h>
#include <folly/OperationCancelled.h>
#include <folly/String.h>
#include <folly/coro/CurrentExecutor.h>
#include <folly/futures/Future.h>
#include <folly/io/Cursor.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <system_error>
#include <stdexcept>
#include <utility>

#include "TemporaryFile.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "idhan/downloader/bindings/fetch/ByteStreamSource.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::js
{

static constexpr std::size_t chunk_size { 256 * 1024 };

static folly::coro::Task< std::vector< std::byte > > readFileRange(
	std::shared_ptr< const FileIOUring > file,
	const std::size_t offset,
	const std::size_t length )
{
	std::vector< std::byte > chunk;
	while ( chunk.size() < length )
	{
		auto bytes { co_await file->read( offset + chunk.size(), length - chunk.size() ) };
		if ( bytes.empty() ) throw std::runtime_error { "File ended before the end of the Blob" };

		if ( chunk.empty() )
			chunk = std::move( bytes );
		else
			chunk.insert( chunk.end(), bytes.begin(), bytes.end() );
	}

	co_return chunk;
}

class DiskStreamSource final : public fetch::ByteStreamSource
{
	std::shared_ptr< const FileIOUring > m_file;
	std::size_t m_next;
	std::size_t m_end;
	std::optional< folly::SemiFuture< std::vector< std::byte > > > m_read_ahead {};

	void startReadAhead( folly::Executor::KeepAlive<> executor )
	{
		if ( m_next == m_end ) return;

		const auto length { std::min( chunk_size, m_end - m_next ) };
		auto task { readFileRange( m_file, m_next, length ) };
		m_read_ahead = folly::coro::co_withExecutor( std::move( executor ), std::move( task ) ).start();
		m_next += length;
	}

  public:

	DiskStreamSource(
		std::shared_ptr< const FileIOUring > file,
		const std::size_t offset,
		const std::size_t length ) noexcept :
	  m_file( std::move( file ) ),
	  m_next( offset ),
	  m_end( offset + length )
	{}

	folly::coro::Task< std::vector< std::byte > > read() override
	{
		const auto& token { co_await folly::coro::co_current_cancellation_token };
		if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

		const bool finished { !m_read_ahead && m_next == m_end };
		if ( finished ) co_return std::vector< std::byte > {};

		const auto executor { folly::getKeepAliveToken( co_await folly::coro::co_current_executor ) };
		if ( !m_read_ahead ) startReadAhead( executor );

		auto pending { std::move( *m_read_ahead ) };
		m_read_ahead.reset();
		auto bytes { co_await std::move( pending ) };
		startReadAhead( executor );
		co_return bytes;
	}
};

class ChunkStreamSource final : public fetch::ByteStreamSource
{
	std::unique_ptr< folly::IOBuf > m_chunks;
	folly::io::Cursor m_cursor;

  public:

	explicit ChunkStreamSource( std::unique_ptr< folly::IOBuf > chunks ) :
	  m_chunks( std::move( chunks ) ),
	  m_cursor( m_chunks.get() )
	{}

	folly::coro::Task< std::vector< std::byte > > read() override
	{
		if ( m_cursor.isAtEnd() ) co_return std::vector< std::byte > {};

		const auto& token { co_await folly::coro::co_current_cancellation_token };
		if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

		std::vector< std::byte > bytes( chunk_size );
		bytes.resize( m_cursor.pullAtMost( bytes.data(), bytes.size() ) );
		co_return bytes;
	}
};

struct BlobBuffer
{
	std::vector< std::byte > bytes {};
};

static JSValue convertFromNative( JSContext* context, BlobBuffer&& buffer )
{
	const auto* bytes { reinterpret_cast< const std::uint8_t* >( buffer.bytes.data() ) };
	return JS_NewArrayBufferCopy( context, bytes, buffer.bytes.size() );
}

static std::string normalizeType( std::string type )
{
	const bool printable {
		std::ranges::all_of( type, []( const char character ) { return character >= 0x20 && character <= 0x7e; } )
	};
	if ( !printable ) return {};

	folly::toLowerAscii( type );
	return type;
}

Blob::Blob( FileIOUring file, std::string type ) :
  m_file( std::make_shared< FileIOUring >( std::move( file ) ) ),
  m_length( m_file->size() ),
  m_type( normalizeType( std::move( type ) ) )
{}

Blob::Blob( std::unique_ptr< folly::IOBuf > chunks, std::string type ) :
  m_chunks( std::move( chunks ) ),
  m_length( m_chunks->computeChainDataLength() ),
  m_type( normalizeType( std::move( type ) ) )
{}

Blob::Blob( const Blob& source, const std::size_t offset, const std::size_t length, std::string type ) :
  m_file( source.m_file ),
  m_chunks( source.m_chunks ),
  m_offset( offset ),
  m_length( length ),
  m_type( normalizeType( std::move( type ) ) )
{}

static std::expected< std::size_t, JSException > sliceIndex(
	const std::shared_ptr< JSContext >& context,
	const std::optional< JSValueHandle >& argument,
	const std::size_t length,
	const std::size_t default_index )
{
	if ( !argument ) return default_index;

	double number {};
	if ( JS_ToFloat64( context.get(), &number, argument->get() ) < 0 )
		return std::unexpected { JSException::take( context ) };

	if ( std::isnan( number ) ) return 0;

	const auto index { std::trunc( number ) };
	const auto limit { static_cast< double >( length ) };
	const auto relative { index < 0 ? limit + index : index };
	if ( relative <= 0 ) return 0;

	if ( relative >= limit ) return length;

	return static_cast< std::size_t >( relative );
}

std::expected< std::shared_ptr< Blob >, JSException > Blob::slice(
	const JSObject& receiver,
	std::optional< JSValueHandle > start,
	std::optional< JSValueHandle > end,
	std::optional< std::string > content_type ) const
{
	const auto& context { receiver.context() };
	auto first_e { sliceIndex( context, start, m_length, 0 ) };
	if ( !first_e.has_value() ) return std::unexpected { std::move( first_e.error() ) };

	const auto first { *first_e };
	auto last_e { sliceIndex( context, end, m_length, m_length ) };
	if ( !last_e.has_value() ) return std::unexpected { std::move( last_e.error() ) };

	const auto last { std::max( *last_e, first ) };
	return std::shared_ptr< Blob > {
		new Blob( *this, m_offset + first, last - first, std::move( content_type ).value_or( "" ) )
	};
}

std::unique_ptr< folly::IOBuf > Blob::memoryChunks() const
{
	std::unique_ptr< folly::IOBuf > slice;
	if ( !m_chunks ) return slice;

	folly::io::Cursor cursor { m_chunks.get() };
	cursor.skip( m_offset );
	cursor.clone( slice, m_length );
	return slice;
}

folly::coro::Task< folly::File > Blob::openFile() const
{
	auto& io { IOUring::getInstance() };
	const bool whole_file { m_file && m_offset == 0 && m_length == m_file->size() };
	if ( whole_file )
	{
		const auto path { std::format( "/proc/self/fd/{}", m_file->nativeHandle() ) };
		const int descriptor { co_await io.openFile( path, O_RDONLY | O_CLOEXEC, 0 ) };
		if ( descriptor < 0 )
			throw std::system_error { -descriptor, std::generic_category(), "Opening Blob for import" };

		co_return folly::File { descriptor, true };
	}

	auto file { co_await createTemporaryFile() };
	auto reader { source() };
	std::size_t offset {};
	for ( auto bytes = co_await reader->read(); !bytes.empty(); bytes = co_await reader->read() )
	{
		co_await io.write( static_cast< IOUring::NativeHandle >( file.fd() ), bytes, offset );
		offset += bytes.size();
	}

	co_return file;
}

std::shared_ptr< fetch::ByteStreamSource > Blob::source() const
{
	if ( m_chunks ) return std::make_shared< ChunkStreamSource >( memoryChunks() );

	return std::make_shared< DiskStreamSource >( m_file, m_offset, m_length );
}

std::shared_ptr< fetch::ReadableStream > Blob::stream() const
{
	return std::make_shared< fetch::ReadableStream >( source() );
}

static folly::coro::Task< BlobBuffer > readBuffer(
	std::shared_ptr< fetch::ByteStreamSource > source,
	const std::size_t length )
{
	BlobBuffer buffer;
	buffer.bytes.reserve( length );
	while ( buffer.bytes.size() < length )
	{
		auto chunk { co_await source->read() };
		buffer.bytes.insert( buffer.bytes.end(), chunk.begin(), chunk.end() );
	}

	co_return buffer;
}

static folly::coro::Task< std::string > readText(
	std::shared_ptr< fetch::ByteStreamSource > source,
	const std::size_t length )
{
	std::string text;
	text.reserve( length );
	while ( text.size() < length )
	{
		auto chunk { co_await source->read() };
		text.append( reinterpret_cast< const char* >( chunk.data() ), chunk.size() );
	}

	if ( text.starts_with( "\xef\xbb\xbf" ) ) text.erase( 0, 3 );

	co_return text;
}

JSValueHandle Blob::arrayBuffer( const JSObject& receiver ) const
{
	const auto& context { receiver.context() };
	return JSValueHandle { context, startPromise( context.get(), readBuffer( source(), m_length ), {} ) };
}

JSValueHandle Blob::text( const JSObject& receiver ) const
{
	const auto& context { receiver.context() };
	return JSValueHandle { context, startPromise( context.get(), readText( source(), m_length ), {} ) };
}

} // namespace idhan::js
