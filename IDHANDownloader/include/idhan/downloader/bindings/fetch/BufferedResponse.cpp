#include "BufferedResponse.hpp"

#include <folly/ScopeGuard.h>

#include <array>
#include <concepts>
#include <utility>

#include "ByteStreamSource.hpp"

namespace idhan::js::fetch
{

template < typename Buffer >
static folly::coro::Task< Buffer > readResponse( std::shared_ptr< ByteStreamSource > source )
{
	auto cancel { folly::makeGuard( [ &source ] { source->cancel(); } ) };
	Buffer buffer {};
	buffer.reserve( source->remainingSize() );
	for ( auto chunk = co_await source->read(); !chunk.empty(); chunk = co_await source->read() )
	{
		if constexpr ( std::same_as< Buffer, std::string > )
			buffer.append( reinterpret_cast< const char* >( chunk.data() ), chunk.size() );
		else
			buffer.insert( buffer.end(), chunk.begin(), chunk.end() );
	}

	cancel.dismiss();
	co_return buffer;
}

folly::coro::Task< std::string > readResponseText( std::shared_ptr< ByteStreamSource > source )
{
	auto text { co_await readResponse< std::string >( std::move( source ) ) };
	if ( text.starts_with( "\xef\xbb\xbf" ) ) text.erase( 0, 3 );

	co_return text;
}

folly::coro::Task< std::vector< std::byte > > readResponseBytes( std::shared_ptr< ByteStreamSource > source )
{
	return readResponse< std::vector< std::byte > >( std::move( source ) );
}

folly::coro::Task< ArrayBufferBytes > readArrayBuffer( std::shared_ptr< ByteStreamSource > source )
{
	co_return ArrayBufferBytes { co_await readResponseBytes( std::move( source ) ) };
}

JSValue convertFromNative( JSContext* ctx, JsonText&& body )
{
	return JS_ParseJSON( ctx, body.text.data(), body.text.size(), "<body>" );
}

folly::coro::Task< JsonText > readJson( std::shared_ptr< ByteStreamSource > source )
{
	co_return JsonText { co_await readResponseText( std::move( source ) ) };
}

JSValue convertFromNative( JSContext* ctx, Uint8ArrayBytes&& body )
{
	const JSValueHandle buffer { ctx, newArrayBuffer( ctx, body.bytes ) };
	if ( buffer.isException() ) return JS_EXCEPTION;

	std::array< JSValue, 3 > arguments { { buffer.get(), JS_UNDEFINED, JS_UNDEFINED } };
	return JS_NewTypedArray( ctx, arguments.size(), arguments.data(), JS_TYPED_ARRAY_UINT8 );
}

folly::coro::Task< Uint8ArrayBytes > readUint8Array( std::shared_ptr< ByteStreamSource > source )
{
	co_return Uint8ArrayBytes { co_await readResponseBytes( std::move( source ) ) };
}

class EmptySource final : public ByteStreamSource
{
  public:

	folly::coro::Task< std::vector< std::byte > > read() override { co_return std::vector< std::byte > {}; }
};

std::shared_ptr< ByteStreamSource > emptySource()
{
	return std::make_shared< EmptySource >();
}

} // namespace idhan::js::fetch
