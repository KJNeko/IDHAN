#pragma once

#include <json/json.h>

#include <filesystem>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace idhan::hydrus::ptr
{

struct DefinitionsUpdate
{
	std::unordered_map< int, std::string > hash_ids_to_hashes;
	std::unordered_map< int, std::string > tag_ids_to_tags;
};

struct ContentUpdateMapping
{
	int tag_id;
	std::vector< int > hash_ids;
};

struct ContentUpdate
{
	std::vector< ContentUpdateMapping > mappings_add;
	std::vector< std::pair< int, int > > tag_parents_add;
	std::vector< std::pair< int, int > > tag_siblings_add;

	std::vector< ContentUpdateMapping > mappings_delete;
	std::vector< std::pair< int, int > > tag_parents_delete;
	std::vector< std::pair< int, int > > tag_siblings_delete;
};

struct MetadataUpdateEntry
{
	int index;
	std::vector< std::string > hashes;
	int64_t begin;
	int64_t end;
};

struct MetadataUpdate
{
	std::vector< MetadataUpdateEntry > updates;
	int64_t next_update_due;
};

using ParsedUpdate = std::variant< DefinitionsUpdate, ContentUpdate, MetadataUpdate >;

std::vector< char > readFile( const std::filesystem::path& path );

Json::Value decompressToJson( const std::vector< char >& compressed_data );

ParsedUpdate parseUpdateFile( const std::filesystem::path& path );

ParsedUpdate parseUpdateBytes( const std::vector< char >& compressed_data );

ParsedUpdate parseUpdateJson( const Json::Value& root );

DefinitionsUpdate parseDefinitionsUpdate( const Json::Value& serialisable_info );
ContentUpdate parseContentUpdate( const Json::Value& serialisable_info );
MetadataUpdate parseMetadataUpdate( const Json::Value& serialisable_info );

MetadataUpdate parseMetadataCacheJson( const Json::Value& root );

} // namespace idhan::hydrus::ptr
