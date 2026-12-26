#include "ptr/PTRFileParser.hpp"

#include <json/json.h>
#include <spdlog/spdlog.h>

#include <fstream>
#include <simdjson.h>
#include <stdexcept>
#include <string>
#include <utility>
#include <zlib.h>

#include "ptr/PTRConstants.hpp"

namespace idhan::hydrus::ptr
{

std::vector< char > readFile( const std::filesystem::path& path )
{
	spdlog::trace( "Reading file: {} ", path.string() );

	std::ifstream file( path, std::ios::binary | std::ios::ate );
	if ( !file )
	{
		spdlog::error( "Failed to open file: {} ", path.string() );
		throw std::runtime_error( "Failed to open file: " + path.string() );
	}

	const auto size = file.tellg();
	file.seekg( 0 );

	std::vector< char > data( size );
	if ( !file.read( data.data(), size ) )
	{
		spdlog::error( "Failed to read {} bytes from file: {}", static_cast< std::streamsize >( size ), path.string() );
		throw std::runtime_error( "Failed to read file: " + path.string() );
	}

	spdlog::trace( "Read {} bytes from {}", static_cast< std::streamsize >( size ), path.string() );
	return data;
}

static std::vector< char > decompress( const std::vector< char >& compressed_data )
{
	spdlog::trace( "Decompressing {} bytes of zlib data", compressed_data.size() );

	z_stream strm {};
	strm.zalloc = nullptr;
	strm.zfree = nullptr;
	strm.opaque = nullptr;
	strm.next_in = reinterpret_cast< Bytef* >( const_cast< char* >( compressed_data.data() ) );
	strm.avail_in = compressed_data.size();

	if ( inflateInit2( &strm, 15 ) != Z_OK )
	{
		spdlog::error( "zlib inflateInit failed" );
		throw std::runtime_error( "zlib inflateInit failed" );
	}

	std::vector< char > decompressed;
	constexpr std::size_t CHUNK_SIZE { 65536 };
	decompressed.resize( CHUNK_SIZE );
	int ret;

	do
	{
		strm.next_out = reinterpret_cast< Bytef* >( decompressed.data() + strm.total_out );
		strm.avail_out = decompressed.size() - strm.total_out;

		if ( strm.avail_out == 0 )
		{
			decompressed.resize( decompressed.size() + CHUNK_SIZE );
			strm.next_out = reinterpret_cast< Bytef* >( decompressed.data() + strm.total_out );
			strm.avail_out = CHUNK_SIZE;
		}

		ret = inflate( &strm, Z_NO_FLUSH );
	}
	while ( ret == Z_OK );

	decompressed.resize( strm.total_out );
	inflateEnd( &strm );

	if ( ret != Z_STREAM_END )
	{
		spdlog::error( "zlib decompression failed with code {}", ret );
		throw std::runtime_error( "zlib decompression failed" );
	}

	spdlog::trace( "Decompressed to {} bytes", decompressed.size() );

	return decompressed;
}

static Json::Value parseJson( const std::vector< char >& decompressed )
{
	Json::Value root;
	Json::CharReaderBuilder reader_builder;
	std::string parse_errors;

	const auto stream = std::unique_ptr< Json::CharReader >( reader_builder.newCharReader() );
	if ( !stream->parse( decompressed.data(), decompressed.data() + decompressed.size(), &root, &parse_errors ) )
	{
		spdlog::error( "JSON parse error: {}", parse_errors );
		throw std::runtime_error( "JSON parse error: " + parse_errors );
	}

	return root;
}

Json::Value decompressToJson( const std::vector< char >& compressed_data )
{
	return parseJson( decompress( compressed_data ) );
}

static int integer( simdjson::dom::element value )
{
	const auto number = value.get_int64().value();
	if ( !std::in_range< int >( number ) ) throw std::runtime_error( "PTR integer out of range" );
	return static_cast< int >( number );
}

//! Hydrus encodes blocks, actions and rows as [integer, payload] pairs.
template < typename Visit >
static void visitPairs( simdjson::dom::element list, Visit visit )
{
	if ( !list.is_array() ) return;
	for ( const auto entry : list.get_array().value() )
	{
		if ( !entry.is_array() || entry.get_array().value().size() < 2 ) continue;
		visit( integer( entry.at( 0 ).value() ), entry.at( 1 ).value() );
	}
}

static DefinitionsUpdate parseDefinitionsUpdate( simdjson::dom::element info )
{
	DefinitionsUpdate result;
	visitPairs(
		info,
		[ & ]( int type, auto rows )
		{
			if ( type != DEFINITIONS_TYPE_HASHES && type != DEFINITIONS_TYPE_TAGS ) return;
			const bool hashes = type == DEFINITIONS_TYPE_HASHES;
			auto& entries = hashes ? result.hash_ids_to_hashes : result.tag_ids_to_tags;
			if ( rows.is_array() ) entries.reserve( entries.size() + rows.get_array().value().size() );
			visitPairs(
				rows,
				[ & ]( int id, auto text )
				{
					std::string value( text.get_string().value() );
					if ( !hashes ) std::erase( value, '\0' );
					entries.emplace( id, std::move( value ) );
				} );
		} );
	return result;
}

static ContentUpdate parseContentUpdate( simdjson::dom::element info )
{
	ContentUpdate result;
	visitPairs(
		info,
		[ & ]( int type, auto actions )
		{
			if ( type != CONTENT_TYPE_MAPPINGS && type != CONTENT_TYPE_TAG_PARENTS
		         && type != CONTENT_TYPE_TAG_SIBLINGS )
				return;
			visitPairs(
				actions,
				[ & ]( int action, auto rows )
				{
					if ( action != CONTENT_UPDATE_ADD && action != CONTENT_UPDATE_DELETE ) return;
					const bool remove = action == CONTENT_UPDATE_DELETE;
					visitPairs(
						rows,
						[ & ]( int id, auto payload )
						{
							if ( type == CONTENT_TYPE_MAPPINGS )
							{
								if ( !payload.is_array() ) return;
								const auto hashes = payload.get_array().value();
								auto& mappings = remove ? result.mappings_delete : result.mappings_add;
								auto& mapping = mappings.emplace_back( id, std::vector< int > {} );
								mapping.hash_ids.reserve( hashes.size() );
								for ( const auto hash : hashes ) mapping.hash_ids.push_back( integer( hash ) );
							}
							else if ( type == CONTENT_TYPE_TAG_PARENTS )
							{
								auto& parents = remove ? result.tag_parents_delete : result.tag_parents_add;
								parents.emplace_back( id, integer( payload ) );
							}
							else
							{
								auto& aliases = remove ? result.tag_siblings_delete : result.tag_siblings_add;
								aliases.emplace_back( id, integer( payload ) );
							}
						} );
				} );
		} );
	return result;
}

MetadataUpdate parseMetadataUpdate( const Json::Value& serialisable_info )
{
	MetadataUpdate result;

	if ( !serialisable_info.isArray() || serialisable_info.size() < 2 ) return result;

	const auto& updates_array = serialisable_info[ 0 ];
	result.next_update_due = serialisable_info[ 1 ].asInt64();

	if ( !updates_array.isArray() ) return result;

	for ( const auto& entry : updates_array )
	{
		if ( !entry.isArray() || entry.size() < 4 ) continue;

		const auto& hashes = entry[ 1 ];
		if ( !hashes.isArray() )
		{
			spdlog::warn(
				"Skipping metadata update entry (index={}) with missing/invalid \"hashes\" field", entry[ 0 ].asInt() );
			continue;
		}

		MetadataUpdateEntry ue;
		ue.index = entry[ 0 ].asInt();
		for ( const auto& h : hashes ) ue.hashes.push_back( h.asString() );
		ue.begin = entry[ 2 ].asInt64();
		ue.end = entry[ 3 ].asInt64();

		result.updates.push_back( std::move( ue ) );
	}

	return result;
}

MetadataUpdate parseMetadataCacheJson( const Json::Value& root )
{
	MetadataUpdate result;

	const auto& updates_arr = root[ "updates" ];
	if ( updates_arr.isArray() )
	{
		for ( const auto& u : updates_arr )
		{
			const auto& hashes = u[ "hashes" ];
			if ( !hashes.isArray() )
			{
				spdlog::warn(
					"Skipping ptr_metadata.json update entry (index={}) with missing/invalid \"hashes\" field",
					u.get( "index", -1 ).asInt() );
				continue;
			}

			MetadataUpdateEntry entry;
			entry.index = u[ "index" ].asInt();
			for ( const auto& h : hashes ) entry.hashes.push_back( h.asString() );
			entry.begin = u[ "begin" ].asInt64();
			entry.end = u[ "end" ].asInt64();
			result.updates.push_back( std::move( entry ) );
		}
	}
	result.next_update_due = root.get( "next_update_due", 0 ).asInt64();

	return result;
}

ParsedUpdate parseUpdateBytes( const std::vector< char >& compressed_data )
{
	auto data = decompress( compressed_data );
	const auto length = data.size();
	data.resize( length + simdjson::SIMDJSON_PADDING );
	// Each scan lane owns its parser. No string views escape the typed conversion.
	thread_local simdjson::dom::parser parser;
	const auto root = parser.parse( data.data(), length, false ).value();
	const auto type = integer( root.at( 0 ).value() );
	const auto info = root.at( 2 ).value();
	switch ( type )
	{
		case SERIALISABLE_TYPE_DEFINITIONS_UPDATE:
			return parseDefinitionsUpdate( info );
		case SERIALISABLE_TYPE_CONTENT_UPDATE:
			return parseContentUpdate( info );
		case SERIALISABLE_TYPE_METADATA:
			data.resize( length );
			return parseMetadataUpdate( parseJson( data )[ 2 ] );
		default:
			throw std::runtime_error( "Unknown serialisable type: " + std::to_string( type ) );
	}
}

ParsedUpdate parseUpdateFile( const std::filesystem::path& path )
{
	const auto data = readFile( path );
	return parseUpdateBytes( data );
}

} // namespace idhan::hydrus::ptr
