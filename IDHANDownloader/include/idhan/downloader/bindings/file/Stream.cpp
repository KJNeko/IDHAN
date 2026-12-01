#include "Stream.hpp"

#include <folly/CancellationToken.h>
#include <folly/OperationCancelled.h>
#include <folly/coro/Baton.h>
#include <folly/coro/CurrentExecutor.h>
#include <folly/io/IOBufQueue.h>
#include <spdlog/spdlog.h>

#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace idhan
{

struct Stream::StreamHead
{
	explicit StreamHead( const std::size_t chunk_size ) : chunk_size( chunk_size ) {}

	const std::size_t chunk_size;
	std::mutex mutex {};
	folly::coro::Baton ready {};
	folly::IOBufQueue pending {};
	std::string error {};
	bool finished {};
	bool cancelled {};
	bool reader_claimed {};
};

Stream::Stream( const std::size_t chunk_size ) : m_head( std::make_shared< StreamHead >( chunk_size ) )
{
	if ( chunk_size == 0 ) throw std::invalid_argument { "Stream chunk size must be positive" };
}

Stream::~Stream()
{
	finish();
}

bool Stream::push( const std::span< const std::byte > bytes )
{
	{
		const std::lock_guard lock { m_head->mutex };
		if ( m_head->finished ) return false;

		if ( bytes.empty() ) return true;

		m_head->pending.append( folly::IOBuf::copyBuffer( bytes.data(), bytes.size() ) );
	}

	spdlog::debug( "Created stream chunk ({} bytes)", bytes.size() );
	m_head->ready.post();
	return true;
}

folly::coro::AsyncGenerator< std::unique_ptr< folly::IOBuf > > Stream::chunks() const
{
	const std::lock_guard lock { m_head->mutex };
	if ( m_head->reader_claimed ) throw std::logic_error { "Stream already has a reader" };

	auto reader { readChunks( m_head ) };
	m_head->reader_claimed = true;
	return reader;
}

folly::coro::AsyncGenerator< std::unique_ptr< folly::IOBuf > > Stream::readChunks( std::shared_ptr< StreamHead > head )
{
	while ( true )
	{
		std::unique_ptr< folly::IOBuf > chunk;
		{
			const auto& token { co_await folly::coro::co_current_cancellation_token };
			const folly::CancellationCallback wake { token, [ &head ] { head->ready.post(); } };
			{
				const std::lock_guard lock { head->mutex };
				if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

				if ( !head->error.empty() ) throw std::runtime_error { head->error };

				if ( !head->pending.empty() )
					chunk = head->pending.splitAtMost( head->chunk_size );
				else if ( head->finished )
					co_return;
				else
				{
					head->ready.reset();
					if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};
				}
			}

			if ( !chunk ) co_await head->ready;
		}

		if ( chunk ) co_yield std::move( chunk );
	}
}

void Stream::finish( const std::string_view error )
{
	{
		const std::lock_guard lock { m_head->mutex };
		if ( m_head->finished ) return;

		if ( !error.empty() )
		{
			m_head->error = error;
			m_head->pending.reset();
		}

		m_head->finished = true;
	}

	m_head->ready.post();
}

bool Stream::cancel()
{
	bool active;
	{
		const std::lock_guard lock { m_head->mutex };
		active = !m_head->finished;
		m_head->finished = true;
		m_head->cancelled = true;
		m_head->pending.reset();
	}

	m_head->ready.post();
	return active;
}

bool Stream::cancelled() const
{
	const std::lock_guard lock { m_head->mutex };
	return m_head->cancelled;
}

} // namespace idhan
