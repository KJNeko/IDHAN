#ifdef __linux__

#include "idhan/io/linux/OpAwaiter.hpp"

#include <folly/Executor.h>

#include <liburing.h>

#include "idhan/io/linux/IOUringLinux.hpp"
#include <spdlog/spdlog.h>

namespace idhan
{

bool OpAwaiter::await_ready() noexcept
{
	return false;
}

void OpAwaiter::await_suspend( const std::coroutine_handle<> h )
{
	m_cont = h;
	m_sqe.user_data = reinterpret_cast< decltype( m_sqe.user_data ) >( new IOUringUserData( this ) );
	m_uring->submit( m_sqe );
}

int OpAwaiter::await_resume() const
{
	return m_result;
}

OpAwaiter::OpAwaiter( IOUringLinux* uring, io_uring_sqe sqe, folly::Executor* executor ) :
  m_uring( uring ),
  m_sqe( sqe ),
  m_executor( executor )
{}

void OpAwaiter::complete( const int result )
{
	m_result = result;

	if ( !m_cont )
	{
		spdlog::critical( "OpAwaiter had no coroutine to resume" );
		return;
	}

	m_executor->add( [ cont = m_cont ] { cont.resume(); } );
}

OpAwaiter::~OpAwaiter() = default;

} // namespace idhan

#endif
