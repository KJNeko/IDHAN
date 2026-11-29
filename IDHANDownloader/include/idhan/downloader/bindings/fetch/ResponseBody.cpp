#include "ResponseBody.hpp"

#include <curl/curl.h>
#include <folly/CancellationToken.h>
#include <folly/OperationCancelled.h>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>

namespace idhan::network
{

static constexpr std::size_t queue_limit { IDHAN_DOWNLOAD_BUFFER_BYTES };
static_assert( queue_limit >= CURL_MAX_WRITE_SIZE );

ResponseBody::PushResult ResponseBody::push( const std::span< const std::byte > bytes )
{
	{
		const std::lock_guard lock { m_mutex };
		if ( m_finished ) return PushResult::closed;

		if ( bytes.size() > queue_limit - m_queue.size() )
		{
			m_paused = true;
			return PushResult::full;
		}

		const auto needed { m_queue.size() + bytes.size() };
		if ( needed > m_queue.capacity() )
			m_queue.reserve( std::max( needed, std::min( queue_limit, m_queue.capacity() * 2 ) ) );

		m_queue.insert( m_queue.end(), bytes.begin(), bytes.end() );
	}

	m_ready.post();
	return PushResult::accepted;
}

folly::coro::Task< std::vector< std::byte > > ResponseBody::read()
{
	const auto& token { co_await folly::coro::co_current_cancellation_token };
	const folly::CancellationCallback cancellation { token, [ this ] { cancel(); } };
	while ( true )
	{
		if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

		std::vector< std::byte > bytes {};
		bool resume_transfer {};

		{
			const std::lock_guard lock { m_mutex };
			if ( !m_error.empty() ) throw std::runtime_error { std::string { m_error } };

			if ( !m_queue.empty() )
			{
				bytes.swap( m_queue );
				resume_transfer = std::exchange( m_paused, false );
			}
			else if ( m_finished )
			{
				if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

				co_return bytes;
			}

			m_ready.reset();
		}

		if ( resume_transfer ) resume();

		if ( !bytes.empty() ) co_return bytes;

		co_await m_ready;
	}
}

void ResponseBody::finish( const std::string_view error )
{
	{
		const std::lock_guard lock { m_mutex };
		if ( m_finished ) return;

		m_finished = true;
		m_error = error;
		if ( !error.empty() ) std::vector< std::byte > {}.swap( m_queue );
	}
	m_ready.post();
}

void ResponseBody::cancel()
{
	bool active {};
	{
		const std::lock_guard lock { m_mutex };
		active = !m_finished;
		m_finished = true;
		std::vector< std::byte > {}.swap( m_queue );
	}
	m_ready.post();
	if ( active ) abort();
}

} // namespace idhan::network
