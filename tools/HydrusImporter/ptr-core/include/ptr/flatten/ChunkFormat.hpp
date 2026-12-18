#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ptr/flatten/DefinitionStore.hpp"
#include "ptr/flatten/TagUsageSet.hpp"

namespace idhan::hydrus::ptr
{

inline constexpr std::array< char, 8 > CHUNK_MAGIC { { 'I', 'D', 'H', 'A', 'N', 'P', 'T', 'C' } };
inline constexpr std::array< char, 8 > RELATIONS_MAGIC { { 'I', 'D', 'H', 'A', 'N', 'P', 'T', 'R' } };
//! Readers reject any other version; re-flatten the corpus to migrate.
inline constexpr std::uint32_t CHUNK_FORMAT_VERSION { 3 };

#pragma pack( push, 1 )

//! Uncompressed prefix of a chunk file.
struct ChunkHeader
{
	std::array< char, 8 > magic;
	std::uint32_t version;
	std::uint64_t body_size;
	std::uint32_t record_count;
	std::uint32_t tag_capacity;
};

#pragma pack( pop )

static_assert( sizeof( ChunkHeader ) == 28, "Chunk header layout is format" );

//! What writing one chunk produced.
struct ChunkStats
{
	std::uint64_t records { 0 };
	std::uint64_t mappings { 0 };
	std::uint64_t missing_definitions { 0 };
};

//! Resolves a PTR tag id to its text.
using TagLookup = std::function< std::optional< std::string_view >( std::uint32_t ) >;

//! Tag IDs are concatenated in record order, additions then removals.
struct PendingRecord
{
	std::array< std::byte, SHA256_BYTES > sha256;
	std::uint32_t adds {};
	std::uint32_t dels {};
};

struct RecordBatch
{
	std::vector< PendingRecord > records;
	std::vector< std::uint32_t > ids;
};

//! Compact payloads use zlib's highest compression setting.
std::vector< std::byte > compressPayload( const std::vector< std::byte >& input );

//! No file is created if none of the mappings has a usable definition.
ChunkStats writeChunk(
	const std::filesystem::path& path,
	const RecordBatch& batch,
	const TagLookup& lookup,
	TagUsageSet& usage );

inline constexpr const char* TAGS_FILENAME { "tags.idhanptr" };

struct TagDefinition
{
	std::uint32_t ptr_tag_id { 0 };
	std::string tag {};
};

bool writeTagDictionary(
	const std::filesystem::path& path,
	const TagUsageSet& usage,
	const TagLookup& lookup,
	const std::function< bool() >& cancelled = {} );

//! The callback receives sorted batches of used PTR tags. Return false to cancel.
void readTagDictionary(
	const std::filesystem::path& path,
	std::uint64_t expected_count,
	const std::function< bool( const std::vector< TagDefinition >& ) >& consume );

//! Decode the sequential dictionary into a fresh definition store for random access.
//! Returning false from progress cancels indexing and leaves the store incomplete.
void indexTagDictionary(
	const std::filesystem::path& path,
	std::uint64_t expected_count,
	DefinitionWriter& writer,
	const std::function< bool( std::size_t ) >& progress );

//! Mapping and relationship records reference the same original PTR tag IDs.
struct ChunkRecord
{
	std::array< std::byte, SHA256_BYTES > sha256 {};
	std::vector< std::uint32_t > add_tag_ids {};
	std::vector< std::uint32_t > del_tag_ids {};
};

//! A whole chunk, decompressed.
struct Chunk
{
	std::vector< ChunkRecord > records {};
};

//! \throws std::runtime_error on bad magic, unknown version, or truncation.
Chunk readChunk( const std::filesystem::path& path );

} // namespace idhan::hydrus::ptr
