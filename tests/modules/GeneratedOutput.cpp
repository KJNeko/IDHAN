#include "GeneratedOutput.hpp"

#include <gtest/gtest.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <vector>

#include "GeneratorSink.hpp"

namespace idhan::modules
{
namespace
{
constexpr auto chunk_size { ipc::GENERATION_CHUNK_BYTES };

TEST( GeneratedOutput, KeepsExactChunkSealedAndEnforcesLimit )
{
	auto first { ipc::MemfdSink::create() };
	ASSERT_TRUE( first );
	runner::GeneratorSink sink { std::move( *first ), chunk_size, {} };
	EXPECT_FALSE( sink.reserve( chunk_size + 1 ) );
	const std::vector< std::byte > bytes( chunk_size );
	ASSERT_TRUE( sink.write( bytes ) );
	EXPECT_FALSE( sink.write( std::span { bytes }.first( 1 ) ) );
	auto fd { sink.finish() };
	ASSERT_TRUE( fd );
	auto blob { ipc::Blob::adoptSealed( std::move( *fd ) ) };
	ASSERT_TRUE( blob );
	EXPECT_EQ( blob->size(), chunk_size );
}

TEST( GeneratedOutput, AssemblesUnknownLengthAcrossWrites )
{
	constexpr auto limit { chunk_size + 2 };
	const auto directory { std::filesystem::temp_directory_path() };
	GeneratedOutput output {};
	auto first { ipc::MemfdSink::create() };
	ASSERT_TRUE( first );
	runner::GeneratorSink sink {
		std::move( *first ),
		limit,
		[ & ]( std::size_t offset, int fd )
		{ return output.append( directory, limit, offset, ipc::UniqueFd { ::dup( fd ) } ); }
	};
	std::vector< std::byte > bytes( limit, std::byte { 1 } );
	bytes[ chunk_size ] = std::byte { 2 };
	ASSERT_TRUE( sink.write( std::span { bytes }.first( chunk_size - 1 ) ) );
	ASSERT_TRUE( sink.write( std::span { bytes }.last( 3 ) ) );
	const auto size { sink.written() };
	auto fd { sink.finish() };
	ASSERT_TRUE( fd );
	EXPECT_FALSE( *fd );

	ipc::Blob result {};
	ASSERT_TRUE( output.finish( result, Json::UInt64 { size }, limit ) );
	EXPECT_TRUE( std::ranges::equal( result.bytes(), bytes ) );
	EXPECT_EQ( ::fcntl( result.fd(), F_GETFL ) & O_ACCMODE, O_RDONLY );
	struct stat info {};
	ASSERT_EQ( ::fstat( result.fd(), &info ), 0 );
	EXPECT_EQ( info.st_nlink, 0u );
}

ipc::UniqueFd sealedChunk( std::size_t size )
{
	auto file { ipc::MemfdSink::create().value() };
	const std::vector< std::byte > bytes( size );
	file->write( bytes ).value();
	return file->seal().value();
}

TEST( GeneratedOutput, RejectsInvalidTransfers )
{
	const auto directory { std::filesystem::temp_directory_path() };
	GeneratedOutput output {};
	ipc::UniqueFd unsealed { ::memfd_create( "unsealed", MFD_ALLOW_SEALING ) };
	ASSERT_EQ( ::ftruncate( unsealed.get(), 1 ), 0 );
	EXPECT_FALSE( output.append( directory, chunk_size, 0, std::move( unsealed ) ) );
	EXPECT_FALSE( output.append( directory, chunk_size, 1, sealedChunk( 1 ) ) );
	EXPECT_FALSE( output.append( directory, chunk_size, 0, sealedChunk( chunk_size + 1 ) ) );
	ASSERT_TRUE( output.append( directory, chunk_size, 0, sealedChunk( chunk_size ) ) );
	EXPECT_FALSE( output.append( directory, chunk_size, 0, sealedChunk( 1 ) ) );
	EXPECT_FALSE( output.append( directory, chunk_size, chunk_size, sealedChunk( 1 ) ) );
	ipc::Blob result {};
	EXPECT_FALSE( output.finish( result, Json::UInt64 { chunk_size + 1 }, chunk_size ) );
}
} // namespace
} // namespace idhan::modules
