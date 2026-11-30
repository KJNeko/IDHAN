#include "Blob.hpp"

#include <fcntl.h>
#include <folly/OperationCancelled.h>
#include <folly/String.h>
#include <folly/coro/CurrentExecutor.h>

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

class DiskStreamSource final : public fetch::ByteStreamSource
{
	std::shared_ptr< const FileIOUring > m_file;
	std::size_t m_next;
	std::size_t m_end;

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
		if ( m_next == m_end ) co_return std::vector< std::byte > {};

		const auto& token { co_await folly::coro::co_current_cancellation_token };
		if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

		constexpr std::size_t chunk_size { 256 * 1024 };
		auto bytes { co_await m_file->read( m_next, std::min( chunk_size, m_end - m_next ) ) };
		if ( bytes.empty() ) throw std::runtime_error { "File ended before the end of the Blob" };

		m_next += bytes.size();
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

Blob::Blob(
	std::shared_ptr< const FileIOUring > file,
	const std::size_t offset,
	const std::size_t length,
	std::string type ) :
  m_file( std::move( file ) ),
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
		new Blob( m_file, m_offset + first, last - first, std::move( content_type ).value_or( "" ) )
	};
}

folly::coro::Task< folly::File > Blob::openFile() const
{
	auto& io { IOUring::getInstance() };
	if ( m_offset == 0 && m_length == m_file->size() )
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
