#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <vector>

#include "fgl/defines.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan
{

class IOUring
{
  public:

	using NativeHandle = std::uintptr_t;

	virtual runtime::Task< std::vector< std::byte > > read(
		NativeHandle handle,
		std::size_t offset,
		std::size_t len ) = 0;

	//! `data` must stay valid until the task completes.
	virtual runtime::Task< void > write(
		NativeHandle handle,
		std::span< const std::byte > data,
		std::size_t offset ) = 0;

	virtual runtime::Task< int > removeFile( std::filesystem::path path ) = 0;
	virtual runtime::Task< int > removeDirectory( std::filesystem::path path ) = 0;

	//! openat(2). Returns the new descriptor, or a negative errno.
	virtual runtime::Task< int > openFile( std::filesystem::path path, int flags, unsigned int mode ) = 0;

	//! close(2). Returns 0 or a negative errno.
	virtual runtime::Task< int > closeFile( NativeHandle handle ) = 0;

	//! fsync(2). Returns 0 or a negative errno.
	virtual runtime::Task< int > syncFile( NativeHandle handle ) = 0;

	//! renameat(2). Atomic, and requires both paths to be on the same filesystem.
	virtual runtime::Task< int > renameFile( std::filesystem::path from, std::filesystem::path to ) = 0;

	virtual runtime::Task< int > createDirectory( std::filesystem::path path, unsigned int mode ) = 0;

	//! mkdirat(2) per missing component, like create_directories. -EEXIST is treated as success.
	virtual runtime::Task< int > createDirectories( std::filesystem::path path ) = 0;

	//! The error is a negative errno.
	virtual runtime::Task< std::expected< std::uint64_t, int > > fileSize( std::filesystem::path path ) = 0;

	//! Follows symlinks, like status(2). The error is a negative errno.
	virtual runtime::Task< std::expected< std::filesystem::file_status, int > > fileStatus(
		std::filesystem::path path ) = 0;

	//! Associates a file handle with this backend. Required by IOCP; no-op for other backends.
	virtual void associateHandle( [[maybe_unused]] NativeHandle handle ) {}

	virtual ~IOUring() = default;
	IOUring() = default;

	FGL_DELETE_COPY( IOUring );
	FGL_DELETE_MOVE( IOUring );

	static IOUring& getInstance();

	static void init();
};

class [[nodiscard]] FileIOUring
{
	struct FileDescriptor
	{
		int m_fd { -1 };
		explicit FileDescriptor( int fd );

		~FileDescriptor();

		// Owns the fd; copying would double-close.
		FGL_DELETE_COPY( FileDescriptor );
		FileDescriptor( FileDescriptor&& other ) noexcept;
		FileDescriptor& operator=( FileDescriptor&& other ) noexcept;

		operator int() const;
	};

	FileDescriptor m_fd;

	std::size_t m_size;
	std::filesystem::path m_path;
	bool m_readonly { true };

	[[nodiscard]] IOUring::NativeHandle nativeHandle() const;

	FGL_DELETE_COPY( FileIOUring );

  public:

	constexpr static auto ReadOnly { true };
	constexpr static auto ReadWrite { false };

	explicit FileIOUring( const std::filesystem::path& path, bool readonly = ReadOnly );

	explicit FileIOUring( int fd, std::size_t size, bool readonly = ReadOnly );
	~FileIOUring();
	FGL_DEFAULT_MOVE( FileIOUring );

	[[nodiscard]] std::size_t size() const;
	[[nodiscard]] const std::filesystem::path& path() const;

	[[nodiscard]] runtime::Task< std::vector< std::byte > > read( std::size_t offset, std::size_t len ) const;

	//! Reads the whole file into one owned buffer. Chunked at 512 MiB because io_uring's per-SQE
	//! length field is a __u32, so no single op can cover a file of 4 GiB or more.
	[[nodiscard]] runtime::Task< std::vector< std::byte > > readAll() const;

	//! `data` must stay valid until the task completes.
	[[nodiscard]] runtime::Task< void > write( std::span< const std::byte > data, std::size_t offset = 0 ) const;

	//! Releases the descriptor through the backend; the destructor closes it synchronously if this never runs.
	//! Returns 0 or a negative errno.
	[[nodiscard]] runtime::Task< int > close();

	//! Flushes the file to storage. Returns 0 or a negative errno.
	[[nodiscard]] runtime::Task< int > sync() const;

	FileIOUring() = delete;
};

} // namespace idhan
