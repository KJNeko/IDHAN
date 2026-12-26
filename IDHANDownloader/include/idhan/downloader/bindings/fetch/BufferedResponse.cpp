#include "BufferedResponse.hpp"

#include <folly/ScopeGuard.h>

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
	return readResponse< std::string >( std::move( source ) );
}

folly::coro::Task< std::vector< std::byte > > readResponseBytes( std::shared_ptr< ByteStreamSource > source )
{
	return readResponse< std::vector< std::byte > >( std::move( source ) );
}

folly::coro::Task< ArrayBufferBytes > readArrayBuffer( std::shared_ptr< ByteStreamSource > source )
{
	co_return ArrayBufferBytes { co_await readResponseBytes( std::move( source ) ) };
}

} // namespace idhan::js::fetch
