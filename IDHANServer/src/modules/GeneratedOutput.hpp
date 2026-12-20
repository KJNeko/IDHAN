#pragma once

#include <json/value.h>

#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <mutex>
#include <unistd.h>

#include "idhan/errnoMessage.hpp"
#include "ipc/Blob.hpp"

namespace idhan::modules
{

// Only the server writes this anonymous file. No writable descriptor crosses IPC.
// A call owns its partial output, so failure, timeout and worker exit discard it.
class GeneratedOutput
{
	std::mutex m_mutex {};
	ipc::UniqueFd m_file {};
	std::size_t m_written {};
	bool m_finished {};

  public:

	[[nodiscard]] std::expected< void, std::string > append(
		const std::filesystem::path& directory,
		std::size_t limit,
		std::uint64_t offset,
		ipc::UniqueFd fd )
	{
		auto chunk { ipc::Blob::adoptSealed( std::move( fd ), ipc::GENERATION_CHUNK_BYTES ) };
		if ( !chunk ) return std::unexpected( chunk.error() );

		const std::lock_guard guard { m_mutex };
		if ( m_finished || offset != m_written || !chunk->size() )
			return std::unexpected( "Unexpected generated file chunk" );
		if ( chunk->size() > limit - m_written )
			return std::unexpected( "Generated file exceeds the configured size limit" );

		if ( !m_file )
		{
			m_file.reset( ::open( directory.c_str(), O_TMPFILE | O_EXCL | O_RDWR | O_CLOEXEC, 0400 ) );
			if ( !m_file ) return std::unexpected( errnoMessage( "Creating temporary generated file failed" ) );
		}

		auto bytes { chunk->bytes() };
		while ( !bytes.empty() )
		{
			const auto count { ::write( m_file.get(), bytes.data(), bytes.size() ) };
			if ( count < 0 && errno == EINTR ) continue;
			if ( count <= 0 ) return std::unexpected( errnoMessage( "Writing generated file failed" ) );
			m_written += static_cast< std::size_t >( count );
			bytes = bytes.subspan( static_cast< std::size_t >( count ) );
		}
		return {};
	}

	[[nodiscard]] std::expected< void, std::string > finish(
		ipc::Blob& result,
		const Json::Value& size,
		std::size_t limit )
	{
		const std::lock_guard guard { m_mutex };
		m_finished = true;
		if ( !m_file )
		{
			if ( !result.valid() || result.size() > limit
			     || ( !size.isNull() && ( !size.isUInt64() || size.asUInt64() != result.size() ) ) )
				return std::unexpected( "Invalid generated file size" );
			return {};
		}

		if ( result.valid() || !size.isUInt64() || size.asUInt64() != m_written
		     || m_written <= ipc::GENERATION_CHUNK_BYTES )
			return std::unexpected( "Incomplete or conflicting generated file result" );

		const auto path { std::format( "/proc/self/fd/{}", m_file.get() ) };
		ipc::UniqueFd reader { ::open( path.c_str(), O_RDONLY | O_CLOEXEC ) };
		if ( !reader ) return std::unexpected( errnoMessage( "Reopening generated file read-only failed" ) );
		m_file.reset();
		auto blob { ipc::Blob::adopt( std::move( reader ) ) };
		if ( !blob ) return std::unexpected( blob.error() );
		result = std::move( *blob );
		return {};
	}
};
} // namespace idhan::modules
