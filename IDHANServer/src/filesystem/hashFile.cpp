#include "hashFile.hpp"

#include <algorithm>
#include <span>
#include <stdexcept>

#include "idhan/SHA256Hasher.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::filesystem
{

runtime::Task< SHA256 > hashFile( std::filesystem::path path )
{
	FileIOUring file { path };
	co_return co_await hashFile( file.nativeHandle(), file.size() );
}

runtime::Task< SHA256 > hashFile( const IOUring::NativeHandle descriptor, const std::size_t size )
{
	auto& io { IOUring::getInstance() };
	SHA256Hasher hasher;
	constexpr std::size_t chunk_size { 1024 * 1024 };
	std::size_t offset {};
	while ( offset < size )
	{
		const auto chunk { co_await io.read( descriptor, offset, std::min( chunk_size, size - offset ) ) };
		if ( chunk.empty() ) throw std::runtime_error { "File ended while calculating its hash" };

		hasher.update( std::span< const std::byte > { chunk } );
		offset += chunk.size();
	}
	co_return hasher.finish();
}

} // namespace idhan::filesystem
