#include "ptr/flatten/ChunkFormat.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <stdexcept>
#include <unordered_map>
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

ChunkStats writeChunk(
	const std::filesystem::path& path,
	const RecordBatch& batch,
	const TagLookup& lookup,
	TagUsageSet& usage )
{
	ChunkStats stats {};

	auto distinct = batch.ids;
	std::ranges::sort( distinct );
	distinct.erase( std::ranges::unique( distinct ).begin(), distinct.end() );

	// distinct is already ascending, so the table it produces is sorted by ptr_tag_id.
	std::vector< ChunkStringEntry > strings;
	std::unordered_map< std::uint32_t, std::uint32_t > id_to_index;
	strings.reserve( distinct.size() );
	id_to_index.reserve( distinct.size() );

	for ( const auto tag_id : distinct )
	{
		const auto text = lookup( tag_id );
		if ( !text.has_value() ) continue;

		id_to_index.emplace( tag_id, static_cast< std::uint32_t >( strings.size() ) );
		strings.push_back( ChunkStringEntry { tag_id, std::string( *text ) } );

		usage.mark( tag_id );
	}

	std::vector< std::byte > body;
	body.reserve( batch.records.size() * 40 + batch.ids.size() * 4 + strings.size() * 24 );

	for ( const auto& entry : strings )
	{
		appendPod( body, entry.ptr_tag_id );
		appendPod( body, static_cast< std::uint32_t >( entry.tag.size() ) );
		const auto* const bytes = reinterpret_cast< const std::byte* >( entry.tag.data() );
		body.insert( body.end(), bytes, bytes + entry.tag.size() );
	}

	auto remaining = std::span { batch.ids };
	const auto encode = [ & ]( std::uint32_t count )
	{
		std::uint32_t written {};
		for ( const auto id : remaining.first( count ) )
		{
			const auto it = id_to_index.find( id );
			if ( it == id_to_index.end() )
			{
				++stats.missing_definitions;
				continue;
			}
			appendPod( body, it->second );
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
	header.string_count = static_cast< std::uint32_t >( strings.size() );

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
	std::vector< ChunkStringEntry > strings;
	std::size_t offset;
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
	auto body = inflateBuffer( compressed, header.body_size );

	std::vector< ChunkStringEntry > strings;
	if ( header.string_count > body.size() / 8 ) throw std::runtime_error( "Invalid string count" );
	std::size_t offset { 0 };

	strings.reserve( header.string_count );
	for ( std::uint32_t i = 0; i < header.string_count; ++i )
	{
		ChunkStringEntry entry {};
		entry.ptr_tag_id = takePod< std::uint32_t >( body, offset, "a string table id" );
		const auto length = takePod< std::uint32_t >( body, offset, "a string table length" );

		if ( offset + length > body.size() ) throw std::runtime_error( "Chunk truncated inside the string table" );
		entry.tag.assign( reinterpret_cast< const char* >( body.data() + offset ), length );
		offset += length;

		strings.push_back( std::move( entry ) );
	}

	return { header, std::move( body ), std::move( strings ), offset };
}

RelationsFile readRelationsFile( const std::filesystem::path& path )
{
	auto [ header, body, strings, offset ] = readFileBody( path, RELATIONS_MAGIC );
	RelationsFile result { .strings = std::move( strings ) };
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
			if ( a >= header.string_count || b >= header.string_count || op > 1 )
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
	auto [ header, body, strings, offset ] = readFileBody( path, CHUNK_MAGIC );
	Chunk chunk { .strings = std::move( strings ) };
	if ( header.record_count > ( body.size() - offset ) / 40 ) throw std::runtime_error( "Invalid record count" );
	const auto takeIndices = [ & ]( const std::uint32_t count )
	{
		std::vector< std::uint32_t > out;
		if ( count > ( body.size() - offset ) / 4 ) throw std::runtime_error( "Invalid index count" );
		out.reserve( count );
		for ( std::uint32_t i = 0; i < count; ++i )
		{
			auto index = takePod< std::uint32_t >( body, offset, "a tag index" );
			if ( index >= header.string_count ) throw std::runtime_error( "Invalid tag index" );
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

		record.add_indices = takeIndices( add_count );
		record.del_indices = takeIndices( del_count );

		chunk.records.push_back( std::move( record ) );
	}

	if ( offset != body.size() ) throw std::runtime_error( "Unexpected trailing chunk data" );
	return chunk;
}

} // namespace idhan::hydrus::ptr
