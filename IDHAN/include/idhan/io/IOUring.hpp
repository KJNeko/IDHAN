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
	virtual runtime::Task< int > removeFileAt( int directory, std::filesystem::path path ) = 0;

	virtual runtime::Task< int > openFile( std::filesystem::path path, int flags, unsigned int mode ) = 0;
	virtual runtime::Task< int > openFileAt(
		int directory,
		std::filesystem::path path,
		int flags,
		unsigned int mode ) = 0;

	virtual runtime::Task< int > closeFile( NativeHandle handle ) = 0;

	virtual runtime::Task< int > syncFile( NativeHandle handle ) = 0;
	virtual runtime::Task< int > reserveFile( NativeHandle handle, std::size_t offset, std::size_t size ) = 0;

	virtual runtime::Task< int > renameFile( std::filesystem::path from, std::filesystem::path to ) = 0;

	virtual runtime::Task< int > createDirectory( std::filesystem::path path, unsigned int mode ) = 0;

	virtual runtime::Task< int > createDirectories( std::filesystem::path path ) = 0;

	virtual runtime::Task< std::expected< std::filesystem::file_status, int > > fileStatus(
		std::filesystem::path path ) = 0;
	virtual runtime::Task< std::expected< std::filesystem::file_status, int > > fileStatusAt(
		int directory,
		std::filesystem::path path,
		int flags ) = 0;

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

		FGL_DELETE_COPY( FileDescriptor );
		FileDescriptor( FileDescriptor&& other ) noexcept;
		FileDescriptor& operator=( FileDescriptor&& other ) noexcept;

		operator int() const;
	};

	FileDescriptor m_fd;

	std::size_t m_size;
	std::filesystem::path m_path;
	bool m_readonly { true };

	FGL_DELETE_COPY( FileIOUring );

  public:

	constexpr static auto ReadOnly { true };
	constexpr static auto ReadWrite { false };

	explicit FileIOUring( const std::filesystem::path& path, bool readonly = ReadOnly );

	explicit FileIOUring( int fd, std::size_t size, bool readonly = ReadOnly );
	~FileIOUring();
	FGL_DEFAULT_MOVE( FileIOUring );

	[[nodiscard]] IOUring::NativeHandle nativeHandle() const;
	[[nodiscard]] std::size_t size() const;
	[[nodiscard]] const std::filesystem::path& path() const;

	[[nodiscard]] runtime::Task< std::vector< std::byte > > read( std::size_t offset, std::size_t len ) const;

	[[nodiscard]] runtime::Task< std::vector< std::byte > > readAll() const;

	//! `data` must stay valid until the task completes.
	[[nodiscard]] runtime::Task< void > write( std::span< const std::byte > data, std::size_t offset = 0 ) const;

	[[nodiscard]] runtime::Task< int > close();

	[[nodiscard]] runtime::Task< int > sync() const;

	FileIOUring() = delete;
};

} // namespace idhan
