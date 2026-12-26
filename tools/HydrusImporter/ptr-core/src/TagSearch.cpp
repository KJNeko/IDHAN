#include "ptr/flatten/TagSearch.hpp"

#include <set>
#include <stdexcept>
#include <unordered_set>

#include "ptr/flatten/Manifest.hpp"

namespace idhan::hydrus::ptr
{

std::optional< std::vector< std::string > > findCompactTags(
	const std::filesystem::path& directory,
	const std::array< std::byte, SHA256_BYTES >& sha256,
	const SearchProgress& progress )
{
	const auto manifest = readManifest( directory );
	const auto total = manifest.chunks.size();
	std::unordered_set< std::uint32_t > ids;
	for ( std::size_t i = 0; i < total; ++i )
	{
		if ( progress && !progress( i, total ) ) return std::nullopt;

		const auto& entry = manifest.chunks[ i ];
		const auto chunk = readChunk( directory / entry.file );
		if ( chunk.records.size() != entry.records )
			throw std::runtime_error( "Chunk record count differs from manifest" );

		// Flatten groups records by PTR hash ID. Multiple IDs can resolve to the same digest.
		for ( const auto& record : chunk.records )
		{
			if ( record.sha256 == sha256 ) ids.insert_range( record.add_tag_ids );
		}
	}

	std::set< std::string > tags;
	if ( !ids.empty() )
	{
		bool cancelled = false;
		readTagDictionary(
			directory / manifest.tags_file,
			manifest.stats.used_tags,
			[ & ]( const auto& batch )
			{
				if ( progress && !progress( total, total ) )
				{
					cancelled = true;
					return false;
				}
				for ( const auto& [ id, tag ] : batch )
				{
					if ( ids.erase( id ) ) tags.insert( tag );
				}
				return !ids.empty();
			} );
		if ( cancelled ) return std::nullopt;
		if ( !ids.empty() ) throw std::runtime_error( "Missing PTR tag definition" );
	}

	return std::vector< std::string >( tags.begin(), tags.end() );
}

} // namespace idhan::hydrus::ptr
