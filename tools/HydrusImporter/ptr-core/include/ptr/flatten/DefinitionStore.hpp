#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace idhan::hydrus::ptr
{

struct DefinitionsUpdate;
inline constexpr std::size_t SHA256_BYTES { 32 };

inline constexpr const char* HASHES_FILENAME { "hashes.bin" };
inline constexpr const char* TAG_INDEX_FILENAME { "tags.idx" };
inline constexpr const char* TAG_BLOB_FILENAME { "tags.blob" };

//! \return The 32 raw bytes of \p hex, or nullopt if it is not exactly 64 hex characters.
std::optional< std::array< std::byte, SHA256_BYTES > > decodeSha256Hex( std::string_view hex );

//! Writes the PTR id-to-value tables as flat, id-indexed sparse files.
//!
//! hashes.bin is a fixed 32-byte stride indexed by hash_id; an all-zero slot means absent.
//! tags.idx is a fixed 8-byte stride of (u32 offset, u32 length) into tags.blob; a zero length
//! means absent.
//!
//! writeHash and writeTag are thread-safe.
//!
//! \warning Construction truncates all three files, so only one writer may exist per directory.
class DefinitionWriter
{
  public:

	//! \warning Truncates hashes.bin, tags.idx and tags.blob in \p dir. See the class note.
	explicit DefinitionWriter( const std::filesystem::path& dir );

	DefinitionWriter( const DefinitionWriter& ) = delete;
	DefinitionWriter& operator=( const DefinitionWriter& ) = delete;
	DefinitionWriter( DefinitionWriter&& ) = delete;
	DefinitionWriter& operator=( DefinitionWriter&& ) = delete;

	~DefinitionWriter();
	void writeUpdate( const DefinitionsUpdate& update );
	void writeTags( std::span< const std::pair< std::uint32_t, std::string_view > > tags );

	//! \param sha256_hex Must be exactly 64 hex characters.
	//! \return true if written.
	bool writeHash( std::uint32_t hash_id, std::string_view sha256_hex );

	//! An empty tag is ignored: a zero length is how the index encodes "absent".
	void writeTag( std::uint32_t tag_id, std::string_view tag );

	std::uint64_t rejectedHashes() const noexcept { return m_rejected_hashes.load( std::memory_order_relaxed ); }

  private:

	int m_hashes_fd { -1 };
	int m_tag_index_fd { -1 };
	int m_tag_blob_fd { -1 };

	//! Guards m_blob_offset only. Held for the reservation, never for the write.
	std::mutex m_blob_mutex {};
	std::uint64_t m_blob_offset { 0 };

	std::atomic< std::uint64_t > m_rejected_hashes { 0 };
};

//! Read-only memory mapping over the files DefinitionWriter produced. Resident cost is page cache, which
//! the kernel reclaims under pressure, rather than heap the process must hold.
class DefinitionReader
{
  public:

	explicit DefinitionReader( const std::filesystem::path& dir );

	DefinitionReader( const DefinitionReader& ) = delete;
	DefinitionReader& operator=( const DefinitionReader& ) = delete;
	DefinitionReader( DefinitionReader&& ) = delete;
	DefinitionReader& operator=( DefinitionReader&& ) = delete;

	~DefinitionReader();

	//! \return A 32-byte view, or nullopt if \p hash_id was never defined.
	std::optional< std::span< const std::byte > > hash( std::uint32_t hash_id ) const;

	//! \return A view into the mmap, valid for this reader's lifetime, or nullopt if undefined.
	std::optional< std::string_view > tag( std::uint32_t tag_id ) const;

	//! One past the highest id tags.idx has a slot for. Sizes a TagUsageSet.
	std::uint32_t tagIdCapacity() const noexcept;

	//! How many tag ids the corpus actually defined, counted once at construction.
	std::uint64_t definedTagCount() const noexcept { return m_defined_tags; }

  private:

	struct Mapping
	{
		const std::byte* data { nullptr };
		std::size_t size { 0 };
	};

	static Mapping mapFile( const std::filesystem::path& path );
	static void unmapFile( Mapping& mapping );

	//! \pre m_tag_index is mapped.
	std::uint64_t countDefinedTags() const noexcept;

	Mapping m_hashes {};
	Mapping m_tag_index {};
	Mapping m_tag_blob {};

	std::uint64_t m_defined_tags { 0 };
};

} // namespace idhan::hydrus::ptr
