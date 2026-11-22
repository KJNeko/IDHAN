#pragma once
#ifdef __linux__

#include <liburing/io_uring.h>
#include <sys/mman.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

#include "fgl/defines.hpp"
#include "idhan/io/IOUring.hpp"

namespace folly
{
class Executor;
}

namespace idhan
{

struct ReadAwaiter;
struct WriteAwaiter;
struct OpAwaiter;

struct IOUringUserData
{
	enum class Type
	{
		READ,
		WRITE,
		OP
	} m_type;

	union
	{
		ReadAwaiter* read_awaiter;
		WriteAwaiter* write_awaiter;
		OpAwaiter* op_awaiter;
	};

	IOUringUserData( ReadAwaiter* r ) : m_type( Type::READ ), read_awaiter( r ) {}

	IOUringUserData( WriteAwaiter* w ) : m_type( Type::WRITE ), write_awaiter( w ) {}

	IOUringUserData( OpAwaiter* o ) : m_type( Type::OP ), op_awaiter( o ) {}

	~IOUringUserData() = default;
};

class IOUringLinux final : public IOUring
{
	//! setupUring() uses m_params when initializing uring_fd.
	io_uring_params m_params;
	//! Keep signed so a negative setup error triggers the synchronous fallback.
	int uring_fd;
	std::shared_ptr< std::atomic< bool > > io_run;

	int setupUring();

  public:

	bool m_iouring_setup { false };
	std::mutex mtx {};

	struct SubmissionRingPointers
	{
		void* mmap { nullptr };
		std::size_t length { 0 };
		unsigned* head { nullptr };
		unsigned* tail { nullptr };
		unsigned* mask { nullptr };
		io_uring_sqe* entries { nullptr };
		unsigned* flags { nullptr };
		unsigned* dropped { nullptr };
		unsigned* array { nullptr };

		SubmissionRingPointers() = default;
		FGL_DELETE_COPY( SubmissionRingPointers );
		SubmissionRingPointers( SubmissionRingPointers&& other ) noexcept;
		SubmissionRingPointers& operator=( SubmissionRingPointers&& ) = delete;
		~SubmissionRingPointers();
	} m_submission_ring;

	struct CommandRingPointers
	{
		void* mmap { nullptr };
		std::size_t length { 0 };
		unsigned* head { nullptr };
		unsigned* tail { nullptr };
		unsigned* mask { nullptr };
		unsigned* overflow { nullptr };
		io_uring_cqe* cqes { nullptr };
		unsigned* flags { nullptr };

		CommandRingPointers() = default;
		FGL_DELETE_COPY( CommandRingPointers );
		CommandRingPointers( CommandRingPointers&& other ) noexcept;
		CommandRingPointers& operator=( CommandRingPointers&& ) = delete;
		~CommandRingPointers();
	} m_command_ring;

  private:

	io_uring_sqe* m_submission_entries { nullptr };

	SubmissionRingPointers setupSubmissionRing();
	CommandRingPointers setupCommandRing();
	void* setupSubmissionEntries() const;

	std::jthread io_thread;

	friend void ioThread(
		const std::stop_token& token,
		IOUringLinux* uring,
		std::shared_ptr< std::atomic< bool > > running );

	std::atomic< unsigned > to_submit { 0 };

	void sendNop();

	inline static IOUringLinux* s_instance { nullptr };

  public:

	FGL_DELETE_COPY( IOUringLinux );
	FGL_DELETE_MOVE( IOUringLinux );

	static IOUringLinux& getLinuxInstance();

	void notifySubmit( unsigned int count ) const;

	WriteAwaiter sendWrite( const io_uring_sqe& sqe, folly::Executor* executor );
	ReadAwaiter sendRead(
		const io_uring_sqe& sqe,
		std::shared_ptr< std::vector< std::byte > >& data,
		folly::Executor* executor );
	OpAwaiter sendOp( const io_uring_sqe& sqe, folly::Executor* executor );

	runtime::Task< std::vector< std::byte > > read( NativeHandle handle, std::size_t offset, std::size_t len ) override;

	runtime::Task< void > write( NativeHandle handle, std::span< const std::byte > data, std::size_t offset ) override;

	runtime::Task< int > removeFile( std::filesystem::path path ) override;
	runtime::Task< int > removeDirectory( std::filesystem::path path ) override;
	runtime::Task< int > openFile( std::filesystem::path path, int flags, unsigned int mode ) override;
	runtime::Task< int > closeFile( NativeHandle handle ) override;
	runtime::Task< int > syncFile( NativeHandle handle ) override;
	runtime::Task< int > renameFile( std::filesystem::path from, std::filesystem::path to ) override;
	runtime::Task< int > createDirectory( std::filesystem::path path, unsigned int mode ) override;
	runtime::Task< int > createDirectories( std::filesystem::path path ) override;
	runtime::Task< std::expected< std::uint64_t, int > > fileSize( std::filesystem::path path ) override;

	runtime::Task< std::expected< std::filesystem::file_status, int > > fileStatus( std::filesystem::path path )
		override;

  private:

	runtime::Task< int > removePath( std::filesystem::path path, int flags );

	//! Unsupported opcodes use the synchronous fallback, including on older kernels.
	static bool opUnsupported( int result );

  public:

	explicit IOUringLinux();
	~IOUringLinux() override;
};

} // namespace idhan

#endif
