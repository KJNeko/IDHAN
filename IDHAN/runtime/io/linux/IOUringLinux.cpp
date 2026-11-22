#ifdef __linux__

#include "idhan/io/linux/IOUringLinux.hpp"

#include <folly/coro/CurrentExecutor.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <cerrno>
#include <cmath>
#include <cstring>
#include <fstream>
#include <liburing.h>
#include <malloc.h>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "idhan/io/linux/OpAwaiter.hpp"
#include "idhan/io/linux/ReadAwaiter.hpp"
#include "idhan/io/linux/WriteAwaiter.hpp"
#include "logging/format_ns.hpp"
#include <spdlog/spdlog.h>

namespace idhan
{

FileIOUring::FileDescriptor::FileDescriptor( const int fd ) : m_fd( fd )
{}

FileIOUring::FileDescriptor::~FileDescriptor()
{
	if ( m_fd >= 0 ) ::close( m_fd );
}

FileIOUring::FileDescriptor::FileDescriptor( FileDescriptor&& other ) noexcept : m_fd( std::exchange( other.m_fd, -1 ) )
{}

FileIOUring::FileDescriptor& FileIOUring::FileDescriptor::operator=( FileDescriptor&& other ) noexcept
{
	if ( this != &other )
	{
		if ( m_fd >= 0 ) ::close( m_fd );
		m_fd = other.m_fd;
		other.m_fd = -1;
	}
	return *this;
}

FileIOUring::FileDescriptor::operator int() const
{
	return m_fd;
}

FileIOUring::FileIOUring( const std::filesystem::path& path, const bool readonly ) :
  m_fd( open( path.c_str(), ( readonly ? O_RDONLY : ( O_RDWR | O_CREAT ) ), 0666 ) ),
  m_size( std::filesystem::file_size( path ) ),
  m_path( path ),
  m_readonly( readonly )
{
	if ( static_cast< int >( m_fd ) < 0 )
		throw std::runtime_error( format_ns::format( "Failed to open file {}", path.string() ) );
}

FileIOUring::FileIOUring( const int fd, const std::size_t size, const bool readonly ) :
  m_fd( fd ),
  m_size( size ),
  m_path( "<anonymous>" ),
  m_readonly( readonly )
{
	if ( static_cast< int >( m_fd ) < 0 ) throw std::runtime_error( "Adopted an invalid file descriptor" );
}

FileIOUring::~FileIOUring() = default;

IOUring::NativeHandle FileIOUring::nativeHandle() const
{
	if ( static_cast< int >( m_fd ) < 0 )
		throw std::runtime_error( format_ns::format( "Invalid file descriptor for file {}", m_path.string() ) );

	// Cast via unsigned int to avoid sign-extension of potentially negative (invalid) fds.
	return static_cast< IOUring::NativeHandle >( static_cast< unsigned int >( static_cast< int >( m_fd ) ) );
}

std::size_t FileIOUring::size() const
{
	return m_size;
}

const std::filesystem::path& FileIOUring::path() const
{
	return m_path;
}

runtime::Task< std::vector< std::byte > > FileIOUring::read( const std::size_t offset, std::size_t len ) const
{
	const auto file_max { m_size };
	if ( offset > file_max ) co_return {};
	if ( offset + len > file_max ) len = file_max - offset;

	co_return co_await IOUring::getInstance().read( nativeHandle(), offset, len );
}

runtime::Task< int > FileIOUring::close()
{
	const int descriptor { std::exchange( m_fd.m_fd, -1 ) };
	if ( descriptor < 0 ) co_return 0;

	co_return co_await IOUring::getInstance().closeFile(
		static_cast< IOUring::NativeHandle >( static_cast< unsigned int >( descriptor ) ) );
}

runtime::Task< int > FileIOUring::sync() const
{
	co_return co_await IOUring::getInstance().syncFile( nativeHandle() );
}

runtime::Task< void > FileIOUring::write( const std::span< const std::byte > data, const std::size_t offset ) const
{
	if ( m_readonly ) throw std::runtime_error( "Unable to write: file opened as read-only" );
	co_await IOUring::getInstance().write( nativeHandle(), data, offset );
}

static IOUringLinux* g_linux_instance { nullptr };

IOUring& IOUring::getInstance()
{
	if ( !g_linux_instance ) throw std::runtime_error( "IOUring not initialised. Call IOUring::init() at startup" );
	return *g_linux_instance;
}

void IOUring::init()
{
	g_linux_instance = new IOUringLinux();
}

int IOUringLinux::setupUring()
{
	std::memset( &m_params, 0, sizeof( m_params ) );
	m_params.flags = 0;

	static constexpr std::size_t queue_depth { 64 };
	static_assert( queue_depth <= 4096, "Queue depth must be less than 4096" );

	const int ret { io_uring_setup( queue_depth, &m_params ) };

	if ( ret < 0 )
		spdlog::error( "io_uring_setup failed: {} ({}); using synchronous I/O", ret, std::strerror( -ret ) );
	else
		spdlog::debug( "io_uring_setup ok: fd={}, features=0x{:x}", ret, static_cast< unsigned >( m_params.features ) );

	return ret;
}

IOUringLinux::SubmissionRingPointers::SubmissionRingPointers( SubmissionRingPointers&& other ) noexcept :
  mmap( std::exchange( other.mmap, nullptr ) ),
  length( std::exchange( other.length, 0 ) ),
  head( other.head ),
  tail( other.tail ),
  mask( other.mask ),
  entries( other.entries ),
  flags( other.flags ),
  dropped( other.dropped ),
  array( other.array )
{}

IOUringLinux::SubmissionRingPointers::~SubmissionRingPointers()
{
	if ( length > 0 ) munmap( mmap, length );
}

IOUringLinux::CommandRingPointers::CommandRingPointers( CommandRingPointers&& other ) noexcept :
  mmap( std::exchange( other.mmap, nullptr ) ),
  length( std::exchange( other.length, 0 ) ),
  head( other.head ),
  tail( other.tail ),
  mask( other.mask ),
  overflow( other.overflow ),
  cqes( other.cqes ),
  flags( other.flags )
{}

IOUringLinux::CommandRingPointers::~CommandRingPointers()
{
	if ( length > 0 ) munmap( mmap, length );
}

IOUringLinux::SubmissionRingPointers IOUringLinux::setupSubmissionRing()
{
	SubmissionRingPointers ptrs {};
	if ( uring_fd < 0 ) return ptrs;

	if ( m_params.features & IORING_FEAT_SINGLE_MMAP )
	{
		const auto sq_len { m_params.sq_off.array + m_params.sq_entries * sizeof( unsigned ) };
		const auto cq_len { m_params.cq_off.cqes + m_params.cq_entries * sizeof( io_uring_cqe ) };
		const auto length { std::max( sq_len, cq_len ) };
		ptrs.length = length;
		ptrs.mmap = mmap(
			nullptr,
			length,
			PROT_READ | PROT_WRITE,
			MAP_SHARED | MAP_POPULATE,
			static_cast< int >( uring_fd ),
			IORING_OFF_SQ_RING );
	}
	else
	{
		ptrs.length = m_params.sq_off.array + m_params.sq_entries * sizeof( unsigned );
		ptrs.mmap = mmap(
			nullptr,
			ptrs.length,
			PROT_READ | PROT_WRITE,
			MAP_SHARED | MAP_POPULATE,
			static_cast< int >( uring_fd ),
			IORING_OFF_SQ_RING );
	}

	const auto& sq_off { m_params.sq_off };
	ptrs.head = reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + sq_off.head );
	ptrs.tail = reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + sq_off.tail );
	ptrs.array = reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + sq_off.array );
	ptrs.mask = reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + sq_off.ring_mask );
	ptrs.flags = reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + sq_off.flags );
	ptrs.dropped = reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + sq_off.dropped );

	return ptrs;
}

IOUringLinux::CommandRingPointers IOUringLinux::setupCommandRing()
{
	CommandRingPointers ptrs {};
	if ( uring_fd < 0 ) return ptrs;

	if ( m_params.features & IORING_FEAT_SINGLE_MMAP )
	{
		ptrs.length = 0;
		ptrs.mmap = m_submission_ring.mmap;
	}
	else
	{
		ptrs.length = m_params.cq_off.cqes + m_params.cq_entries * sizeof( io_uring_cqe );
		ptrs.mmap = mmap(
			nullptr, ptrs.length, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, uring_fd, IORING_OFF_CQ_RING );
	}

	ptrs.head = reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + m_params.cq_off.head );
	ptrs.tail = reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + m_params.cq_off.tail );
	ptrs.mask = reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + m_params.cq_off.ring_mask );
	ptrs.overflow =
		reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + m_params.cq_off.overflow );
	ptrs.cqes = reinterpret_cast< io_uring_cqe* >( static_cast< std::uint8_t* >( ptrs.mmap ) + m_params.cq_off.cqes );
	ptrs.flags = reinterpret_cast< unsigned* >( static_cast< std::uint8_t* >( ptrs.mmap ) + m_params.cq_off.flags );

	return ptrs;
}

void* IOUringLinux::setupSubmissionEntries() const
{
	if ( uring_fd < 0 ) return nullptr;

	return mmap(
		nullptr,
		m_params.sq_entries * sizeof( io_uring_sqe ),
		PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_POPULATE,
		uring_fd,
		IORING_OFF_SQES );
}

void ioThread( const std::stop_token& token, IOUringLinux* uring, std::shared_ptr< std::atomic< bool > > running )
{
	// The constructor publishes the ring pointers and setup result before waking us.
	if ( running->load() == false ) running->wait( false );

	if ( !uring->m_iouring_setup )
	{
		spdlog::warn( "Exiting IOUringLinux watcher thread: io_uring setup failed" );
		return;
	}

	spdlog::info( "IOUringLinux watcher thread started" );

	while ( !token.stop_requested() )
	{
		FGL_ASSERT( uring->uring_fd >= 0, "Invalid io_uring fd" );
		const auto ret {
			io_uring_enter( static_cast< unsigned int >( uring->uring_fd ), 0, 1, IORING_ENTER_GETEVENTS, nullptr )
		};

		if ( ret < 0 )
		{
			spdlog::error( "io_uring_enter failed, code: {}", ret );
			std::this_thread::sleep_for( std::chrono::seconds( 5 ) );
			continue;
		}

		unsigned head { io_uring_smp_load_acquire( uring->m_command_ring.head ) };

		while ( head != io_uring_smp_load_acquire( uring->m_command_ring.tail ) )
		{
			const unsigned index { head & *uring->m_command_ring.mask };
			const auto& cqe { uring->m_command_ring.cqes[ index ] };

			if ( cqe.user_data == 0 )
			{
				if ( token.stop_requested() ) return;
				spdlog::error( "io_uring completion with null user_data" );
				head++;
				continue;
			}

			auto deleter = []( const IOUringUserData* ptr ) { delete ptr; };
			const auto user_data { std::unique_ptr< IOUringUserData, decltype( deleter ) >(
				reinterpret_cast< IOUringUserData* >( cqe.user_data ), deleter ) };

			switch ( user_data->m_type )
			{
				case IOUringUserData::Type::READ:
					user_data->read_awaiter->complete( cqe.res );
					break;
				case IOUringUserData::Type::WRITE:
					user_data->write_awaiter->complete( cqe.res );
					break;
				case IOUringUserData::Type::OP:
					user_data->op_awaiter->complete( cqe.res );
					break;
				default:
					spdlog::error( "IOUringLinux: unknown user_data type" );
					break;
			}

			head++;
		}

		io_uring_smp_store_release( uring->m_command_ring.head, head );
	}
}

void IOUringLinux::sendNop()
{
	std::lock_guard lock { mtx };

	unsigned tail { *m_submission_ring.tail };
	const unsigned index { tail & *m_submission_ring.mask };

	io_uring_sqe sqe {};
	std::memset( &sqe, 0, sizeof( sqe ) );
	io_uring_prep_nop( &sqe );

	m_submission_ring.entries[ index ] = sqe;
	m_submission_ring.array[ index ] = index;
	tail++;

	io_uring_smp_store_release( m_submission_ring.tail, tail );
	notifySubmit( 1 );
}

IOUringLinux& IOUringLinux::getLinuxInstance()
{
	if ( !s_instance ) throw std::runtime_error( "IOUringLinux not initialised" );
	return *s_instance;
}

void IOUringLinux::notifySubmit( const unsigned int count ) const
{
	if ( const auto ret {
			 io_uring_enter( static_cast< unsigned int >( uring_fd ), count, 0, IORING_ENTER_SQ_WAKEUP, nullptr ) };
	     ret < 0 )
		throw std::runtime_error( "io_uring_enter (submit) failed" );
}

IOUringLinux::IOUringLinux() :
  m_params(),
  uring_fd( setupUring() ),
  io_run( std::make_shared< std::atomic< bool > >( false ) ),
  m_submission_ring( setupSubmissionRing() ),
  m_command_ring( setupCommandRing() ),
  m_submission_entries( static_cast< io_uring_sqe* >( setupSubmissionEntries() ) ),
  io_thread( &ioThread, this, io_run )
{
	m_submission_ring.entries = m_submission_entries;
	m_iouring_setup = uring_fd >= 0;

	if ( !m_iouring_setup )
	{
		spdlog::error( "io_uring setup failed; falling back to synchronous I/O" );
		spdlog::warn( "If running in Docker, ensure the container has seccomp=unconfined" );
	}

	s_instance = this;
	io_run->store( true );
	io_run->notify_all();
}

IOUringLinux::~IOUringLinux()
{
	io_thread.request_stop();
	if ( m_iouring_setup ) sendNop();

	io_thread.join();
	spdlog::info( "Joined IOUringLinux watcher thread" );
	if ( m_submission_entries ) munmap( m_submission_entries, m_params.sq_entries * sizeof( io_uring_sqe ) );

	if ( uring_fd >= 0 ) close( uring_fd );
}

WriteAwaiter IOUringLinux::sendWrite( const io_uring_sqe& sqe, folly::Executor* executor )
{
	return WriteAwaiter { this, sqe, executor };
}

ReadAwaiter IOUringLinux::sendRead(
	const io_uring_sqe& sqe,
	std::shared_ptr< std::vector< std::byte > >& data,
	folly::Executor* executor )
{
	return ReadAwaiter { this, sqe, data, executor };
}

OpAwaiter IOUringLinux::sendOp( const io_uring_sqe& sqe, folly::Executor* executor )
{
	return OpAwaiter { this, sqe, executor };
}

bool IOUringLinux::opUnsupported( const int result )
{
	return result == -EINVAL || result == -EOPNOTSUPP || result == -ENOSYS;
}

static int traceOp( const int result, const std::string_view op, const std::string_view target )
{
	if ( result < 0 ) spdlog::trace( "{} {} failed: {}", op, target, strerror( -result ) );
	return result;
}

//! Liburing's SQE contains GNU zero-length arrays. Prepare it outside coroutine
//! frames, then let the awaiter own the submission until await_suspend copies it.
static ReadAwaiter prepareRead(
	IOUringLinux& uring,
	const IOUring::NativeHandle handle,
	const std::size_t offset,
	const std::size_t len,
	std::shared_ptr< std::vector< std::byte > >& buffer,
	folly::Executor* executor )
{
	io_uring_sqe sqe {};
	io_uring_prep_read( &sqe, static_cast< int >( handle ), buffer->data(), static_cast< __u32 >( len ), offset );
	return uring.sendRead( sqe, buffer, executor );
}

static WriteAwaiter prepareWrite(
	IOUringLinux& uring,
	const IOUring::NativeHandle handle,
	const std::span< const std::byte > data,
	const std::size_t offset,
	folly::Executor* executor )
{
	io_uring_sqe sqe {};
	io_uring_prep_write( &sqe, static_cast< int >( handle ), data.data(), static_cast< __u32 >( data.size() ), offset );
	// Without it the kernel copies a buffered write into the page cache inside io_uring_enter, on the submitting thread.
	sqe.flags |= IOSQE_ASYNC;
	return uring.sendWrite( sqe, executor );
}

static OpAwaiter prepareUnlink(
	IOUringLinux& uring,
	const std::filesystem::path& path,
	const int flags,
	folly::Executor* executor )
{
	io_uring_sqe sqe {};
	io_uring_prep_unlinkat( &sqe, AT_FDCWD, path.c_str(), flags );
	return uring.sendOp( sqe, executor );
}

static OpAwaiter prepareClose( IOUringLinux& uring, const IOUring::NativeHandle handle, folly::Executor* executor )
{
	io_uring_sqe sqe {};
	io_uring_prep_close( &sqe, static_cast< int >( handle ) );
	// The last reference's release runs on the submitting thread unless the close goes to a kernel worker.
	sqe.flags |= IOSQE_ASYNC;
	return uring.sendOp( sqe, executor );
}

static OpAwaiter prepareFsync( IOUringLinux& uring, const IOUring::NativeHandle handle, folly::Executor* executor )
{
	io_uring_sqe sqe {};
	io_uring_prep_fsync( &sqe, static_cast< int >( handle ), 0 );
	sqe.flags |= IOSQE_ASYNC;
	return uring.sendOp( sqe, executor );
}

static OpAwaiter prepareOpen(
	IOUringLinux& uring,
	const std::filesystem::path& path,
	const int flags,
	const unsigned int mode,
	folly::Executor* executor )
{
	io_uring_sqe sqe {};
	io_uring_prep_openat( &sqe, AT_FDCWD, path.c_str(), flags, static_cast< mode_t >( mode ) );
	sqe.flags |= IOSQE_ASYNC;
	return uring.sendOp( sqe, executor );
}

static OpAwaiter prepareRename(
	IOUringLinux& uring,
	const std::filesystem::path& from,
	const std::filesystem::path& to,
	folly::Executor* executor )
{
	io_uring_sqe sqe {};
	io_uring_prep_renameat( &sqe, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), 0 );
	return uring.sendOp( sqe, executor );
}

static OpAwaiter prepareMkdir(
	IOUringLinux& uring,
	const std::filesystem::path& path,
	const unsigned int mode,
	folly::Executor* executor )
{
	io_uring_sqe sqe {};
	io_uring_prep_mkdirat( &sqe, AT_FDCWD, path.c_str(), static_cast< mode_t >( mode ) );
	return uring.sendOp( sqe, executor );
}

static OpAwaiter prepareStat(
	IOUringLinux& uring,
	const std::filesystem::path& path,
	struct statx& stx,
	folly::Executor* executor )
{
	io_uring_sqe sqe {};
	io_uring_prep_statx(
		&sqe, AT_FDCWD, path.c_str(), AT_STATX_SYNC_AS_STAT, STATX_SIZE | STATX_TYPE | STATX_MODE, &stx );
	return uring.sendOp( sqe, executor );
}

runtime::Task< std::vector< std::byte > > IOUringLinux::read(
	const NativeHandle handle,
	const std::size_t offset,
	const std::size_t len )
{
	if ( !m_iouring_setup )
	{
		std::vector< std::byte > data {};
		data.resize( len );
		const auto bytes { pread( static_cast< int >( handle ), data.data(), len, static_cast< off_t >( offset ) ) };
		if ( bytes < 0 ) throw std::runtime_error( format_ns::format( "pread failed: {}", strerror( errno ) ) );
		data.resize( static_cast< std::size_t >( bytes ) );
		co_return data;
	}

	if ( len >= std::numeric_limits< __u32 >::max() )
		throw std::runtime_error( "Read length exceeds io_uring u32 limit" );

	auto* executor { co_await folly::coro::co_current_executor };

	auto buffer_ptr { std::make_shared< std::vector< std::byte > >() };
	buffer_ptr->resize( len );

	co_return co_await prepareRead( *this, handle, offset, len, buffer_ptr, executor );
}

runtime::Task< void > IOUringLinux::write(
	const NativeHandle handle,
	const std::span< const std::byte > data,
	const std::size_t offset )
{
	// One op's length is a __u32 and pwrite(2) stops near 2 GiB, so large writes go out in chunks.
	constexpr std::size_t max_write_op { 512ull * 1024ull * 1024ull };

	if ( !m_iouring_setup )
	{
		std::size_t written { 0 };
		while ( written < data.size() )
		{
			const auto chunk { data.subspan( written, std::min( max_write_op, data.size() - written ) ) };
			const auto bytes { pwrite(
				static_cast< int >( handle ), chunk.data(), chunk.size(), static_cast< off_t >( offset + written ) ) };
			if ( bytes < 0 ) throw std::runtime_error( format_ns::format( "pwrite failed: {}", strerror( errno ) ) );

			if ( bytes == 0 ) throw std::runtime_error( "pwrite made no progress" );

			written += static_cast< std::size_t >( bytes );
		}
		co_return;
	}

	auto* executor { co_await folly::coro::co_current_executor };

	std::size_t written { 0 };
	while ( written < data.size() )
	{
		const auto remaining { data.subspan( written, std::min( max_write_op, data.size() - written ) ) };
		const auto bytes { co_await prepareWrite( *this, handle, remaining, offset + written, executor ) };

		if ( bytes == 0 )
			throw std::runtime_error(
				format_ns::format( "io_uring write made no progress after {} of {} bytes", written, data.size() ) );

		written += bytes;
	}
}

runtime::Task< int > IOUringLinux::removeFile( std::filesystem::path path )
{
	return removePath( std::move( path ), 0 );
}

runtime::Task< int > IOUringLinux::removeDirectory( std::filesystem::path path )
{
	return removePath( std::move( path ), AT_REMOVEDIR );
}

runtime::Task< int > IOUringLinux::removePath( const std::filesystem::path path, const int flags )
{
	spdlog::trace( "unlink {}", path.native() );

	if ( m_iouring_setup )
	{
		auto* executor { co_await folly::coro::co_current_executor };

		const auto result { co_await prepareUnlink( *this, path, flags, executor ) };
		if ( !opUnsupported( result ) ) co_return traceOp( result, "unlinkat", path.native() );

		spdlog::trace( "unlinkat unsupported, falling back to blocking unlinkat for {}", path.native() );
	}

	co_return traceOp( unlinkat( AT_FDCWD, path.c_str(), flags ) == 0 ? 0 : -errno, "unlinkat", path.native() );
}

runtime::Task< int > IOUringLinux::openFile(
	const std::filesystem::path path,
	const int flags,
	const unsigned int mode )
{
	spdlog::trace( "open {}", path.native() );

	if ( m_iouring_setup )
	{
		auto* executor { co_await folly::coro::co_current_executor };

		const auto result { co_await prepareOpen( *this, path, flags, mode, executor ) };
		if ( !opUnsupported( result ) ) co_return traceOp( result, "openat", path.native() );

		spdlog::trace( "openat unsupported, falling back to open for {}", path.native() );
	}

	const int descriptor { ::open( path.c_str(), flags, static_cast< mode_t >( mode ) ) };
	co_return traceOp( descriptor >= 0 ? descriptor : -errno, "open", path.native() );
}

runtime::Task< int > IOUringLinux::closeFile( const NativeHandle handle )
{
	if ( m_iouring_setup )
	{
		auto* executor { co_await folly::coro::co_current_executor };

		const auto result { co_await prepareClose( *this, handle, executor ) };
		if ( !opUnsupported( result ) ) co_return result;

		spdlog::trace( "close unsupported, falling back to blocking close for fd {}", handle );
	}

	co_return ::close( static_cast< int >( handle ) ) == 0 ? 0 : -errno;
}

runtime::Task< int > IOUringLinux::syncFile( const NativeHandle handle )
{
	if ( m_iouring_setup )
	{
		auto* executor { co_await folly::coro::co_current_executor };

		const auto result { co_await prepareFsync( *this, handle, executor ) };
		if ( !opUnsupported( result ) ) co_return result;

		spdlog::trace( "fsync unsupported, falling back to blocking fsync for fd {}", handle );
	}

	co_return ::fsync( static_cast< int >( handle ) ) == 0 ? 0 : -errno;
}

runtime::Task< int > IOUringLinux::renameFile( const std::filesystem::path from, const std::filesystem::path to )
{
	spdlog::trace( "rename {} -> {}", from.native(), to.native() );

	if ( m_iouring_setup )
	{
		auto* executor { co_await folly::coro::co_current_executor };

		const auto result { co_await prepareRename( *this, from, to, executor ) };
		if ( !opUnsupported( result ) )
		{
			if ( result < 0 )
				spdlog::trace( "renameat {} -> {} failed: {}", from.native(), to.native(), strerror( -result ) );
			co_return result;
		}

		spdlog::trace( "renameat unsupported, falling back to rename for {}", from.native() );
	}

	const int result { rename( from.c_str(), to.c_str() ) == 0 ? 0 : -errno };

	if ( result < 0 ) spdlog::trace( "rename {} -> {} failed: {}", from.native(), to.native(), strerror( -result ) );

	co_return result;
}

runtime::Task< int > IOUringLinux::createDirectory( const std::filesystem::path path, const unsigned int mode )
{
	if ( m_iouring_setup )
	{
		auto* executor { co_await folly::coro::co_current_executor };
		const int result { co_await prepareMkdir( *this, path, mode, executor ) };
		if ( !opUnsupported( result ) ) co_return traceOp( result, "mkdirat", path.native() );

		spdlog::trace( "mkdirat unsupported, falling back to mkdir for {}", path.native() );
	}

	const int result { mkdir( path.c_str(), static_cast< mode_t >( mode ) ) == 0 ? 0 : -errno };
	co_return traceOp( result, "mkdir", path.native() );
}

runtime::Task< int > IOUringLinux::createDirectories( const std::filesystem::path path )
{
	spdlog::trace( "create directories {}", path.native() );

	std::filesystem::path prefix {};

	for ( const auto& component : path )
	{
		prefix /= component;

		if ( prefix == path.root_path() ) continue;

		const int result { co_await createDirectory( prefix, 0777 ) };
		if ( result != 0 && result != -EEXIST )
		{
			spdlog::trace( "create directories {} aborted at {}", path.native(), prefix.native() );
			co_return result;
		}
	}

	co_return 0;
}

runtime::Task< std::expected< std::uint64_t, int > > IOUringLinux::fileSize( const std::filesystem::path path )
{
	spdlog::trace( "stat {}", path.native() );

	// Lives in the coroutine frame: the kernel fills it in after this coroutine has suspended.
	struct statx stx {};

	std::memset( &stx, 0, sizeof( stx ) );

	if ( m_iouring_setup )
	{
		auto* executor { co_await folly::coro::co_current_executor };

		const auto result { co_await prepareStat( *this, path, stx, executor ) };
		if ( !opUnsupported( result ) )
		{
			if ( result < 0 ) co_return std::unexpected( traceOp( result, "statx", path.native() ) );
			co_return static_cast< std::uint64_t >( stx.stx_size );
		}

		spdlog::trace( "statx unsupported, falling back to blocking statx for {}", path.native() );
	}

	if ( statx( AT_FDCWD, path.c_str(), AT_STATX_SYNC_AS_STAT, STATX_SIZE | STATX_TYPE | STATX_MODE, &stx ) != 0 )
		co_return std::unexpected( traceOp( -errno, "statx", path.native() ) );

	co_return static_cast< std::uint64_t >( stx.stx_size );
}

static std::filesystem::file_status statusFromStat( const struct statx& status )
{
	using std::filesystem::file_type;
	file_type type { file_type::unknown };
	if ( S_ISREG( status.stx_mode ) )
		type = file_type::regular;
	else if ( S_ISDIR( status.stx_mode ) )
		type = file_type::directory;
	else if ( S_ISBLK( status.stx_mode ) )
		type = file_type::block;
	else if ( S_ISCHR( status.stx_mode ) )
		type = file_type::character;
	else if ( S_ISFIFO( status.stx_mode ) )
		type = file_type::fifo;
	else if ( S_ISSOCK( status.stx_mode ) )
		type = file_type::socket;
	else if ( S_ISLNK( status.stx_mode ) )
		type = file_type::symlink;

	return std::filesystem::file_status { type, static_cast< std::filesystem::perms >( status.stx_mode & 07777 ) };
}

runtime::Task< std::expected< std::filesystem::file_status, int > > IOUringLinux::fileStatus(
	const std::filesystem::path path )
{
	struct statx status {};
	if ( m_iouring_setup )
	{
		auto* executor { co_await folly::coro::co_current_executor };
		const int result { co_await prepareStat( *this, path, status, executor ) };
		if ( !opUnsupported( result ) )
		{
			if ( result < 0 ) co_return std::unexpected( result );

			co_return statusFromStat( status );
		}

		spdlog::trace( "statx unsupported, falling back to blocking statx for {}", path.native() );
	}

	// Only used when io_uring or its statx opcode is unavailable.
	if ( statx( AT_FDCWD, path.c_str(), AT_STATX_SYNC_AS_STAT, STATX_TYPE | STATX_MODE, &status ) != 0 )
		co_return std::unexpected( -errno );

	co_return statusFromStat( status );
}

} // namespace idhan

#endif
