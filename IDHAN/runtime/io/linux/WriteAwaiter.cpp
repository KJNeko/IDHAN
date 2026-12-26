#ifdef __linux__

#include "idhan/io/linux/WriteAwaiter.hpp"

#include <folly/Executor.h>

#include <liburing.h>

#include "idhan/io/linux/IOUringLinux.hpp"
#include <spdlog/spdlog.h>
#include "logging/format_ns.hpp"

namespace idhan
{

bool WriteAwaiter::await_ready() noexcept
{
	return false;
}

void WriteAwaiter::await_suspend( const std::coroutine_handle<> h )
{
	m_cont = h;
	m_sqe.user_data = reinterpret_cast< decltype( m_sqe.user_data ) >( new IOUringUserData( this ) );
	m_uring->submit( m_sqe );
}

std::size_t WriteAwaiter::await_resume() const
{
	if ( m_exception ) std::rethrow_exception( m_exception );

	return static_cast< std::size_t >( m_result );
}

WriteAwaiter::WriteAwaiter( IOUringLinux* uring, io_uring_sqe sqe, folly::Executor* executor ) :
  m_uring( uring ),
  m_sqe( sqe ),
  m_executor( executor )
{}

void WriteAwaiter::complete( const int result )
{
	m_result = result;

	if ( result < 0 )
	{
		const auto message { format_ns::format(
			"Failed to write file: {} (fd {}, offset {}, {} bytes)",
			strerror( -result ),
			m_sqe.fd,
			m_sqe.off,
			m_sqe.len ) };

		spdlog::error( message );
		m_exception = std::make_exception_ptr( std::runtime_error( message ) );
	}

	if ( m_cont ) m_executor->add( [ cont = m_cont ] { cont.resume(); } );
}

WriteAwaiter::~WriteAwaiter() = default;

} // namespace idhan

#endif
