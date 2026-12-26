#include "ptr/flatten/ChunkFormat.hpp"

#include <cstring>
#include <format>
#include <fstream>
#include <span>
#include <stdexcept>
#include <utility>
#include <zlib.h>

#include "ptr/flatten/RelationsFile.hpp"

namespace idhan::hydrus::ptr
{

template < typename T >
void appendPod( std::vector< std::byte >& out, const T& value )
{
	const auto* const bytes = reinterpret_cast< const std::byte* >( &value );
	out.insert( out.end(), bytes, bytes + sizeof( T ) );
}

//! Reads a POD from \p body at \p offset, advancing it. Throws rather than reading past the end.
template < typename T >
T takePod( const std::vector< std::byte >& body, std::size_t& offset, const char* const what )
{
	if ( offset + sizeof( T ) > body.size() )
		throw std::runtime_error( std::format( "Chunk truncated while reading {}", what ) );

	T value {};
	std::memcpy( &value, body.data() + offset, sizeof( T ) );
	offset += sizeof( T );
	return value;
}

std::vector< std::byte > compressPayload( const std::vector< std::byte >& input )
{
	// compressBound of 0 is still a positive number, but guard the empty case so data() is valid.
	uLongf bound = ::compressBound( static_cast< uLong >( input.size() ) );
	std::vector< std::byte > out( bound == 0 ? 1 : bound );

	const auto result = ::compress2(
		reinterpret_cast< Bytef* >( out.data() ),
		&bound,
		reinterpret_cast< const Bytef* >( input.data() ),
		static_cast< uLong >( input.size() ),
		Z_BEST_COMPRESSION );

	if ( result != Z_OK ) throw std::runtime_error( "zlib compress2 failed while writing a chunk" );

	out.resize( bound );
	return out;
}

std::vector< std::byte > inflateBuffer( const std::vector< std::byte >& input, const std::uint64_t expected_size )
{
	std::vector< std::byte > out( expected_size );
	if ( expected_size == 0 ) return out;

	uLongf produced = static_cast< uLongf >( expected_size );
	const auto result = ::uncompress(
		reinterpret_cast< Bytef* >( out.data() ),
		&produced,
		reinterpret_cast< const Bytef* >( input.data() ),
		static_cast< uLong >( input.size() ) );

	if ( result != Z_OK ) throw std::runtime_error( "zlib uncompress failed while reading a chunk" );
	if ( produced != expected_size )
		throw std::runtime_error(
			std::format( "Chunk body inflated to {} bytes, header said {}", produced, expected_size ) );

	return out;
}

// Each dictionary block has its own zlib stream so neither side needs the whole table in memory.
static constexpr std::array< char, 8 > TAG_MAGIC { { 'I', 'D', 'H', 'A', 'N', 'P', 'T', 'D' } };
static constexpr std::size_t TAG_BATCH_SIZE { 65536 };

bool writeTagDictionary(
	const std::filesystem::path& path,
	const TagUsageSet& usage,
	const TagLookup& lookup,
	const std::function< bool() >& cancelled )
{
	std::ofstream file { path, std::ios::binary | std::ios::trunc };
	file.exceptions( std::ios::badbit | std::ios::failbit );
	const ChunkHeader header {
		TAG_MAGIC, CHUNK_FORMAT_VERSION, 0, static_cast< std::uint32_t >( usage.count() ), usage.capacity()
	};
	file.write( reinterpret_cast< const char* >( &header ), sizeof( header ) );

	std::vector< std::byte > body;
	std::uint32_t count {};
	const auto flush = [ & ]
	{
		const auto compressed = compressPayload( body );
		const std::array< std::uint64_t, 2 > sizes { { body.size(), compressed.size() } };
		file.write( reinterpret_cast< const char* >( sizes.data() ), sizeof( sizes ) );
		file.write(
			reinterpret_cast< const char* >( compressed.data() ), static_cast< std::streamsize >( compressed.size() ) );
		body.clear();
		count = 0;
	};

	for ( std::uint32_t id = 0; id < usage.capacity(); ++id )
	{
		if ( id % TAG_BATCH_SIZE == 0 && cancelled && cancelled() ) return false;
		if ( !usage.contains( id ) ) continue;
		const auto tag = lookup( id );
		if ( !tag || tag->empty() ) throw std::runtime_error( "Missing used tag definition" );
		appendPod( body, id );
		appendPod( body, static_cast< std::uint32_t >( tag->size() ) );
		const auto bytes = std::as_bytes( std::span { *tag } );
		body.append_range( bytes );
		if ( ++count == TAG_BATCH_SIZE ) flush();
	}
	if ( count ) flush();
	file.close();
	return true;
}

void readTagDictionary(
	const std::filesystem::path& path,
	const std::uint64_t expected_count,
	const std::function< bool( const std::vector< TagDefinition >& ) >& consume )
{
	std::ifstream file { path, std::ios::binary };
	ChunkHeader header {};
	if ( !file.read( reinterpret_cast< char* >( &header ), sizeof( header ) ) || header.magic != TAG_MAGIC
	     || header.version != CHUNK_FORMAT_VERSION || header.record_count != expected_count
	     || expected_count > header.tag_capacity )
		throw std::runtime_error( "Missing or invalid tag dictionary" );

	std::optional< std::uint32_t > previous;
	std::vector< TagDefinition > tags;
	for ( auto remaining = expected_count; remaining; )
	{
		std::array< std::uint64_t, 2 > sizes {};
		if ( !file.read( reinterpret_cast< char* >( sizes.data() ), sizeof( sizes ) ) )
			throw std::runtime_error( "Truncated tag dictionary" );
		const auto [ raw_size, compressed_size ] = sizes;
		if ( !raw_size || raw_size > UINT32_MAX || !compressed_size || compressed_size > compressBound( raw_size ) )
			throw std::runtime_error( "Invalid dictionary block size" );
		std::vector< std::byte > compressed( compressed_size );
		if ( !file.read(
				 reinterpret_cast< char* >( compressed.data() ), static_cast< std::streamsize >( compressed_size ) ) )
			throw std::runtime_error( "Truncated dictionary block" );
		const auto body = inflateBuffer( compressed, raw_size );
		std::size_t offset {};
		tags.clear();
		while ( offset < body.size() )
		{
			const auto id = takePod< std::uint32_t >( body, offset, "tag ID" );
			const auto length = takePod< std::uint32_t >( body, offset, "tag length" );
			if ( id >= header.tag_capacity || ( previous && id <= *previous ) || !length
			     || length > body.size() - offset || tags.size() >= TAG_BATCH_SIZE || tags.size() >= remaining )
				throw std::runtime_error( "Invalid tag definition" );
			tags.push_back( { id, std::string( reinterpret_cast< const char* >( body.data() + offset ), length ) } );
			offset += length;
			previous = id;
		}
		remaining -= tags.size();
		if ( !consume( tags ) ) return;
	}
	if ( file.peek() != EOF ) throw std::runtime_error( "Trailing dictionary data" );
}

void indexTagDictionary(
	const std::filesystem::path& path,
	std::uint64_t expected_count,
	DefinitionWriter& writer,
	const std::function< bool( std::size_t ) >& progress )
{
	std::size_t indexed {};
	std::vector< std::pair< std::uint32_t, std::string_view > > tags;
	readTagDictionary(
		path,
		expected_count,
		[ & ]( const auto& entries )
		{
			tags.clear();
			tags.reserve( entries.size() );
			for ( const auto& [ id, text ] : entries ) tags.emplace_back( id, text );
			writer.writeTags( tags );
			indexed += entries.size();
			return progress( indexed );
		} );
}

ChunkStats writeChunk(
	const std::filesystem::path& path,
	const RecordBatch& batch,
	const TagLookup& lookup,
	TagUsageSet& usage )
{
	ChunkStats stats {};

	std::vector< std::byte > body;
	body.reserve( batch.records.size() * 40 + batch.ids.size() * 4 );

	auto remaining = std::span { batch.ids };
	const auto encode = [ & ]( std::uint32_t count )
	{
		std::uint32_t written {};
		for ( const auto id : remaining.first( count ) )
		{
			// A marked ID already has a valid definition in this generation.
			if ( !usage.contains( id ) )
			{
				if ( !lookup( id ) )
				{
					++stats.missing_definitions;
					continue;
				}
				usage.mark( id );
			}
			appendPod( body, id );
			++written;
		}
		remaining = remaining.subspan( count );
		stats.mappings += written;
		return written;
	};
	for ( const auto& record : batch.records )
	{
		const auto start = body.size();
		body.append_range( record.sha256 );
		const auto counts = body.size();
		body.resize( counts + 2 * sizeof( std::uint32_t ) );
		const auto adds = encode( record.adds );
		const auto dels = encode( record.dels );
		if ( adds == 0 && dels == 0 )
		{
			body.resize( start );
			continue;
		}
		++stats.records;
		std::memcpy( body.data() + counts, &adds, sizeof( adds ) );
		std::memcpy( body.data() + counts + sizeof( adds ), &dels, sizeof( dels ) );
	}

	if ( stats.records == 0 ) return stats;
	ChunkHeader header {};
	header.magic = CHUNK_MAGIC;
	header.version = CHUNK_FORMAT_VERSION;
	header.body_size = body.size();
	header.record_count = static_cast< std::uint32_t >( stats.records );
	header.tag_capacity = usage.capacity();

	const auto compressed = compressPayload( body );

	std::ofstream file { path, std::ios::binary | std::ios::trunc };
	if ( !file ) throw std::runtime_error( std::format( "Failed to open chunk {} for writing", path.string() ) );

	file.write( reinterpret_cast< const char* >( &header ), sizeof( header ) );
	file.write(
		reinterpret_cast< const char* >( compressed.data() ), static_cast< std::streamsize >( compressed.size() ) );
	file.close();
	if ( !file ) throw std::runtime_error( std::format( "Failed to write chunk {}", path.string() ) );

	return stats;
}

struct DecodedFile
{
	ChunkHeader header;
	std::vector< std::byte > body;
};

static DecodedFile readFileBody( const std::filesystem::path& path, const std::array< char, 8 >& magic )
{
	std::ifstream file { path, std::ios::binary | std::ios::ate };
	if ( !file ) throw std::runtime_error( std::format( "Failed to open chunk {}", path.string() ) );

	const auto file_size = static_cast< std::uint64_t >( file.tellg() );
	if ( file_size < sizeof( ChunkHeader ) )
		throw std::runtime_error( std::format( "Chunk {} is too small to hold a header", path.string() ) );

	file.seekg( 0 );

	ChunkHeader header {};
	file.read( reinterpret_cast< char* >( &header ), sizeof( header ) );

	if ( header.magic != magic )
		throw std::runtime_error( std::format( "Chunk {} has the wrong magic", path.string() ) );
	if ( header.version != CHUNK_FORMAT_VERSION )
		throw std::runtime_error(
			std::format(
				"Chunk {} is format version {}, expected {}", path.string(), header.version, CHUNK_FORMAT_VERSION ) );

	std::vector< std::byte > compressed( file_size - sizeof( ChunkHeader ) );
	if ( !compressed.empty() )
		file.read(
			reinterpret_cast< char* >( compressed.data() ), static_cast< std::streamsize >( compressed.size() ) );

	if ( !file ) throw std::runtime_error( "Failed to read compact file" );
	return { header, inflateBuffer( compressed, header.body_size ) };
}

RelationsFile readRelationsFile( const std::filesystem::path& path )
{
	auto [ header, body ] = readFileBody( path, RELATIONS_MAGIC );
	RelationsFile result {};
	std::size_t offset {};
	const auto parents = takePod< std::uint32_t >( body, offset, "parent count" );
	const auto siblings = takePod< std::uint32_t >( body, offset, "sibling count" );
	if ( std::uint64_t { parents } + siblings != header.record_count
	     || body.size() - offset != 9ULL * header.record_count )
		throw std::runtime_error( "Invalid relationship counts" );
	const auto decode = [ & ]( auto& records, std::uint32_t count )
	{
		records.reserve( count );
		for ( std::uint32_t i = 0; i < count; ++i )
		{
			auto a = takePod< std::uint32_t >( body, offset, "first tag" );
			auto b = takePod< std::uint32_t >( body, offset, "second tag" );
			auto op = takePod< std::uint8_t >( body, offset, "operation" );
			if ( a >= header.tag_capacity || b >= header.tag_capacity || op > 1 )
				throw std::runtime_error( "Invalid relationship" );
			records.push_back( { a, b, static_cast< EventOp >( op ) } );
		}
	};
	decode( result.parents, parents );
	decode( result.siblings, siblings );
	return result;
}

Chunk readChunk( const std::filesystem::path& path )
{
	auto [ header, body ] = readFileBody( path, CHUNK_MAGIC );
	Chunk chunk {};
	std::size_t offset {};
	if ( header.record_count > ( body.size() - offset ) / 40 ) throw std::runtime_error( "Invalid record count" );
	const auto takeIndices = [ & ]( const std::uint32_t count )
	{
		std::vector< std::uint32_t > out;
		if ( count > ( body.size() - offset ) / 4 ) throw std::runtime_error( "Invalid index count" );
		out.reserve( count );
		for ( std::uint32_t i = 0; i < count; ++i )
		{
			auto index = takePod< std::uint32_t >( body, offset, "a tag index" );
			if ( index >= header.tag_capacity ) throw std::runtime_error( "Invalid tag index" );
			out.push_back( index );
		}
		return out;
	};

	chunk.records.reserve( header.record_count );
	for ( std::uint32_t i = 0; i < header.record_count; ++i )
	{
		ChunkRecord record {};

		if ( offset + SHA256_BYTES > body.size() ) throw std::runtime_error( "Chunk truncated inside a record hash" );
		std::memcpy( record.sha256.data(), body.data() + offset, SHA256_BYTES );
		offset += SHA256_BYTES;

		const auto add_count = takePod< std::uint32_t >( body, offset, "an add count" );
		const auto del_count = takePod< std::uint32_t >( body, offset, "a delete count" );

		record.add_tag_ids = takeIndices( add_count );
		record.del_tag_ids = takeIndices( del_count );

		chunk.records.push_back( std::move( record ) );
	}

	if ( offset != body.size() ) throw std::runtime_error( "Unexpected trailing chunk data" );
	return chunk;
}

} // namespace idhan::hydrus::ptr
