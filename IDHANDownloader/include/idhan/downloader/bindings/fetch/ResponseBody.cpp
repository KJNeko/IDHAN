#include "ResponseBody.hpp"

#include <curl/curl.h>
#include <folly/CancellationToken.h>
#include <folly/OperationCancelled.h>
#include <folly/executors/GlobalExecutor.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdlib>
#include <new>
#include <stdexcept>
#include <utility>

#include "idhan/downloader/bindings/file/TemporaryFile.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::network
{

static constexpr std::size_t initial_memory_capacity { 128 * 1024 };
static constexpr std::size_t memory_limit { 16 * 1024 * 1024 };
static constexpr std::size_t disk_extent_size { 64 * 1024 * 1024 };
static constexpr std::size_t flush_size { 1024 * 1024 };
static constexpr std::size_t staging_limit { 4 * flush_size };
static constexpr std::size_t read_size { IDHAN_DOWNLOAD_BUFFER_BYTES };
static_assert( staging_limit >= CURL_MAX_WRITE_SIZE );

ResponseBody::PushResult ResponseBody::push( const std::span< const std::byte > bytes )
{
	std::vector< std::byte > prefix;
	bool start_writer {};
	bool notify_writer {};
	bool notify_reader {};
	{
		const std::lock_guard lock { m_mutex };
		if ( m_finished ) return PushResult::closed;

		if ( m_spilling )
		{
			if ( bytes.size() > staging_limit - m_staged.size() )
			{
				m_paused = true;
				return PushResult::full;
			}

			m_staged.insert( m_staged.end(), bytes.begin(), bytes.end() );
		}
		else
		{
			const auto buffered { bytes.first( std::min( bytes.size(), memory_limit - m_memory.size() ) ) };
			const auto needed { m_memory.size() + buffered.size() };
			if ( needed > m_memory.capacity() )
			{
				auto capacity { initial_memory_capacity };
				while ( capacity < needed )
				{
					capacity *= 2;
				}

				m_memory.reserve( capacity );
			}

			m_memory.insert( m_memory.end(), buffered.begin(), buffered.end() );
			if ( m_memory.size() == memory_limit )
			{
				const auto overflow { bytes.subspan( buffered.size() ) };
				m_staged.assign( overflow.begin(), overflow.end() );
				prefix.swap( m_memory );
				m_spilling = true;
				start_writer = true;
			}
		}
		m_received += bytes.size();
		notify_reader = !m_spilling;
		notify_writer = m_spilling && ( m_staged.size() >= flush_size || m_reader_waiting );
	}

	if ( start_writer ) startSpool( std::move( prefix ), true );
	if ( notify_writer ) m_writer_ready.post();

	if ( notify_reader ) m_ready.post();
	return PushResult::accepted;
}

void ResponseBody::startSpool( std::vector< std::byte > prefix, const bool reserve_immediately )
{
	const auto self { shared_from_this() };
	folly::coro::co_withExecutor(
		folly::getGlobalCPUExecutor(), spool( self, std::move( prefix ), reserve_immediately ) )
		.start(
			[ self ]( auto result )
			{
				if ( result.hasException() ) self->spoolFailed( result.exception().what().c_str() );
			} );
}

folly::coro::Task<> ResponseBody::spool(
	std::shared_ptr< ResponseBody > body,
	std::vector< std::byte > prefix,
	const bool reserve_immediately )
{
	IOUring::init();
	const auto* configured { std::getenv( "IDHAN_DOWNLOADER_SPOOL_PATH" ) };
	auto temporary { co_await js::createTemporaryFile( configured ? configured : "" ) };
	const auto file { std::make_shared< folly::File >( std::move( temporary ) ) };
	{
		const std::lock_guard lock { body->m_mutex };
		if ( body->m_cancelled || !body->m_error.empty() ) co_return;

		body->m_file = file;
	}

	spdlog::debug( "Spooling HTTP response to a temporary file ({} bytes buffered)", prefix.size() );
	auto& io { IOUring::getInstance() };
	const auto fd { static_cast< IOUring::NativeHandle >( file->fd() ) };
	std::size_t offset {};
	std::size_t reserved_until {};
	bool can_reserve { true };
	for ( auto batch = std::move( prefix );; )
	{
		for ( std::size_t written {}; written < batch.size(); )
		{
			const auto length { std::min( flush_size, batch.size() - written ) };
			{
				const std::lock_guard lock { body->m_mutex };
				if ( body->m_cancelled || !body->m_error.empty() ) co_return;
			}
			const bool reserve { reserve_immediately || offset + length >= memory_limit };
			if ( reserve && can_reserve && offset + length > reserved_until )
			{
				const int result { co_await io.reserveFile( fd, reserved_until, disk_extent_size ) };
				if ( result == 0 )
				{
					spdlog::debug(
						"Reserved {} HTTP response spool bytes at offset {}", disk_extent_size, reserved_until );
					reserved_until += disk_extent_size;
				}
				else
				{
					can_reserve = false;
					spdlog::debug( "HTTP response spool reservation unavailable ({}). Writing in chunks", -result );
				}
			}

			co_await io.write( fd, std::span { batch }.subspan( written, length ), offset );
			written += length;
			offset += length;
			{
				const std::lock_guard lock { body->m_mutex };
				body->m_written = offset;
			}
			spdlog::debug( "Flushed {} HTTP response bytes to disk ({} total)", length, offset );
			body->m_ready.post();
		}

		std::vector< std::byte > {}.swap( batch );
		bool resume_transfer {};
		bool finished;
		{
			const std::lock_guard lock { body->m_mutex };
			if ( body->m_cancelled || !body->m_error.empty() ) co_return;

			if ( body->m_staged.size() >= flush_size || body->m_finished || body->m_reader_waiting || body->m_paused )
			{
				batch.swap( body->m_staged );
				resume_transfer = body->m_paused;
				body->m_paused = false;
			}
			finished = body->m_finished && batch.empty();
			body->m_writer_ready.reset();
		}

		if ( resume_transfer && body->resume ) body->resume();

		if ( finished )
		{
			body->m_ready.post();
			co_return;
		}

		if ( batch.empty() ) co_await body->m_writer_ready;
	}
}

void ResponseBody::spoolFailed( std::string error )
{
	bool abort_transfer {};
	{
		const std::lock_guard lock { m_mutex };
		if ( m_cancelled || !m_error.empty() ) return;

		abort_transfer = !m_finished;
		m_finished = true;
		m_error = std::move( error );
		std::vector< std::byte > {}.swap( m_staged );
		m_file.reset();
	}
	m_ready.post();
	if ( abort_transfer && abort ) abort();
}

folly::coro::Task< std::vector< std::byte > > ResponseBody::read()
{
	const auto& token { co_await folly::coro::co_current_cancellation_token };
	const folly::CancellationCallback cancellation { token, [ this ] { cancel(); } };
	while ( true )
	{
		if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

		std::shared_ptr< folly::File > file;
		std::size_t offset {};
		std::size_t length {};
		{
			const std::lock_guard lock { m_mutex };
			if ( !m_error.empty() ) throw std::runtime_error { m_error };

			if ( m_cancelled ) co_return std::vector< std::byte > {};

			if ( !m_spilling && m_read_offset < m_memory.size() )
			{
				const auto bytes { std::span { m_memory }.subspan( m_read_offset ) };
				const auto chunk { bytes.first( std::min( bytes.size(), read_size ) ) };
				m_read_offset += chunk.size();
				m_reader_waiting = false;
				co_return std::vector< std::byte >( chunk.begin(), chunk.end() );
			}

			if ( m_spilling && m_read_offset < m_written )
			{
				file = m_file;
				offset = m_read_offset;
				length = std::min( m_written - offset, read_size );
			}
			else if ( m_finished && ( !m_spilling || m_read_offset == m_received ) )
			{
				co_return std::vector< std::byte > {};
			}

			m_reader_waiting = !file;
			m_ready.reset();
		}

		if ( file )
		{
			auto& io { IOUring::getInstance() };
			auto bytes { co_await io.read( static_cast< IOUring::NativeHandle >( file->fd() ), offset, length ) };
			if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};

			const std::lock_guard lock { m_mutex };
			if ( !m_error.empty() ) throw std::runtime_error { m_error };

			if ( m_cancelled ) co_return std::vector< std::byte > {};

			if ( bytes.empty() ) throw std::runtime_error { "Short read from the HTTP response spool" };

			m_read_offset += bytes.size();
			co_return bytes;
		}

		m_writer_ready.post();
		co_await m_ready;
	}
}

folly::coro::Task< FileIOUring > ResponseBody::takeFile()
{
	const auto& token { co_await folly::coro::co_current_cancellation_token };
	const folly::CancellationCallback cancellation { token, [ this ] { cancel(); } };
	std::vector< std::byte > prefix;
	bool start_writer {};
	{
		const std::lock_guard lock { m_mutex };
		if ( !m_error.empty() ) throw std::runtime_error { m_error };

		if ( m_cancelled ) throw folly::OperationCancelled {};

		if ( m_read_offset != 0 ) throw std::logic_error { "The response body has already been read" };

		if ( !m_spilling )
		{
			m_spilling = true;
			prefix.swap( m_memory );
			start_writer = true;
		}
	}

	if ( start_writer ) startSpool( std::move( prefix ), false );

	for ( ;; )
	{
		std::shared_ptr< folly::File > file;
		std::size_t size {};
		{
			const std::lock_guard lock { m_mutex };
			if ( !m_error.empty() ) throw std::runtime_error { m_error };

			if ( m_cancelled ) throw folly::OperationCancelled {};

			if ( m_finished && m_written == m_received )
			{
				file = m_file;
				size = m_written;
			}
			m_ready.reset();
		}

		if ( file )
		{
			auto descriptor { file->dup() };
			co_return FileIOUring { descriptor.release(), size };
		}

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
		if ( !error.empty() )
		{
			std::vector< std::byte > {}.swap( m_memory );
			std::vector< std::byte > {}.swap( m_staged );
			m_file.reset();
		}
		else if ( !m_spilling )
		{
			try
			{
				m_memory.shrink_to_fit();
			}
			catch ( const std::bad_alloc& )
			{}
		}
	}
	m_ready.post();
	m_writer_ready.post();
}

void ResponseBody::cancel()
{
	bool active {};
	{
		const std::lock_guard lock { m_mutex };
		active = !m_finished;
		m_finished = true;
		m_cancelled = true;
		std::vector< std::byte > {}.swap( m_memory );
		std::vector< std::byte > {}.swap( m_staged );
		m_file.reset();
	}
	m_ready.post();
	m_writer_ready.post();
	if ( active && abort ) abort();
}

} // namespace idhan::network
