#include "ResponseBody.hpp"

#include <folly/CancellationToken.h>
#include <folly/OperationCancelled.h>
#include <folly/ScopeGuard.h>
#include <folly/Try.h>
#include <folly/io/Cursor.h>

#include <stdexcept>
#include <utility>

#include "idhan/downloader/bindings/file/Blob.hpp"

namespace idhan::network
{

ResponseBody::ResponseBody() : m_stream( IDHAN_DOWNLOAD_BUFFER_BYTES ), m_chunks( m_stream.chunks() )
{}

ResponseBody::PushResult ResponseBody::push( const std::span< const std::byte > bytes )
{
	return m_stream.push( bytes ) ? PushResult::accepted : PushResult::closed;
}

folly::coro::Task< std::unique_ptr< folly::IOBuf > > ResponseBody::nextChunk()
{
	const auto& token { co_await folly::coro::co_current_cancellation_token };
	if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

	if ( m_error ) std::rethrow_exception( m_error );

	auto result { co_await folly::coro::co_awaitTry( m_chunks.next() ) };
	if ( result.hasException() )
	{
		m_error = result.exception().to_exception_ptr();
		m_chunks = {};
		std::rethrow_exception( m_error );
	}

	auto& chunk { result.value() };
	if ( !chunk )
	{
		m_chunks = {};
		co_return nullptr;
	}

	co_return std::move( *chunk );
}

folly::coro::Task< std::vector< std::byte > > ResponseBody::read()
{
	if ( m_reading.test_and_set() ) throw std::logic_error { "The response body already has a pending read" };

	const auto reading { folly::makeGuard( [ this ] { m_reading.clear(); } ) };
	const auto& token { co_await folly::coro::co_current_cancellation_token };
	const folly::CancellationCallback cancellation { token, [ this ] { cancel(); } };
	auto chunk { co_await nextChunk() };
	if ( !chunk ) co_return std::vector< std::byte > {};

	m_consumed = true;
	std::vector< std::byte > bytes( chunk->computeChainDataLength() );
	folly::io::Cursor cursor { chunk.get() };
	cursor.pull( bytes.data(), bytes.size() );
	co_return bytes;
}

folly::coro::Task< std::shared_ptr< js::Blob > > ResponseBody::takeBlob( std::string type )
{
	if ( m_reading.test_and_set() ) throw std::logic_error { "The response body already has a pending read" };

	const auto reading { folly::makeGuard( [ this ] { m_reading.clear(); } ) };
	if ( m_consumed ) throw std::logic_error { "The response body has already been read" };

	m_consumed = true;
	const auto& token { co_await folly::coro::co_current_cancellation_token };
	const folly::CancellationCallback cancellation { token, [ this ] { cancel(); } };
	auto cancel_on_error { folly::makeGuard( [ this ] { cancel(); } ) };
	std::unique_ptr< folly::IOBuf > chunks;
	for ( auto chunk = co_await nextChunk(); chunk; chunk = co_await nextChunk() )
	{
		if ( chunks )
			chunks->appendToChain( std::move( chunk ) );
		else
			chunks = std::move( chunk );
	}

	if ( token.isCancellationRequested() || m_stream.cancelled() ) throw folly::OperationCancelled {};

	if ( !chunks ) chunks = folly::IOBuf::create( 0 );

	auto blob { std::make_shared< js::Blob >( std::move( chunks ), std::move( type ) ) };
	cancel_on_error.dismiss();
	co_return blob;
}

void ResponseBody::finish(
	const std::string_view error,
	const std::optional< std::chrono::system_clock::time_point > remote_time )
{
	m_remote_time = remote_time;
	m_stream.finish( error );
}

void ResponseBody::cancel()
{
	const bool active { m_stream.cancel() };
	if ( active && abort ) abort();
}

} // namespace idhan::network
