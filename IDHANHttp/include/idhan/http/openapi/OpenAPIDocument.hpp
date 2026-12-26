#pragma once

#include <algorithm>
#include <span>
#include <tuple>
#include <vector>

#include "idhan/http/openapi/OpenAPIAuthentication.hpp"
#include "idhan/http/openapi/OpenAPIJson.hpp"
#include "idhan/http/openapi/OpenAPIRecords.hpp"

namespace idhan::http
{

consteval std::string compileOpenAPIDocument(
	std::span< const std::string_view > fragments,
	std::string_view title,
	std::string_view version,
	OpenAPIAuthentication authentication )
{
	std::vector< std::tuple< std::string_view, std::string_view, std::string_view, std::string_view > > operations;
	std::vector< std::tuple< std::string_view, std::string_view, std::string_view > > schemas;
	std::vector< std::string_view > operation_ids;
	for ( const auto fragment : fragments )
	{
		std::size_t offset {};
		while ( offset < fragment.size() )
		{
			const auto kind { nextOpenAPIRecordField( fragment, offset ) };
			const auto name { nextOpenAPIRecordField( fragment, offset ) };
			if ( kind == "s" )
			{
				const auto schema { nextOpenAPIRecordField( fragment, offset ) };
				const auto type_name { nextOpenAPIRecordField( fragment, offset ) };
				schemas.emplace_back( name, schema, type_name );
			}
			else if ( kind == "o" )
			{
				const auto method { nextOpenAPIRecordField( fragment, offset ) };
				const auto operation_id { nextOpenAPIRecordField( fragment, offset ) };
				const auto operation { nextOpenAPIRecordField( fragment, offset ) };
				operation_ids.push_back( operation_id );
				operations.emplace_back( name, method, operation_id, operation );
			}
			else
				throw "Invalid compiled OpenAPI record";
		}
	}
	std::ranges::sort( operations );
	std::ranges::sort( schemas, {}, []( const auto& schema ) { return std::get< 0 >( schema ); } );
	std::ranges::sort( operation_ids );
	for ( std::size_t index { 1 }; index < operations.size(); ++index )
	{
		const auto& [ path, method, operation_id, operation ] { operations[ index ] };
		const auto& previous { operations[ index - 1 ] };
		if ( path == std::get< 0 >( previous ) && method == std::get< 1 >( previous ) ) throw "Duplicate OpenAPI route";
	}
	for ( std::size_t index { 1 }; index < operation_ids.size(); ++index )
	{
		if ( operation_ids[ index ] == operation_ids[ index - 1 ] ) throw "Duplicate OpenAPI operationId";
	}
	for ( std::size_t index { 1 }; index < schemas.size(); ++index )
	{
		const auto& [ name, schema, type_name ] { schemas[ index ] };
		const auto& [ previous_name, previous_schema, previous_type ] { schemas[ index - 1 ] };
		if ( name != previous_name ) continue;

		if ( type_name != previous_type ) throw "Conflicting OpenAPI component types";

		if ( schema != previous_schema ) throw "Conflicting OpenAPI component names";
	}
	std::string json { "{\"openapi\":\"3.2.1\",\"info\":{\"title\":" + openAPIQuote( title )
		               + ",\"version\":" + openAPIQuote( version ) + "},\"servers\":[{\"url\":\"/\"}],\"paths\":{" };
	std::size_t document_size { 512 + title.size() * 6 + version.size() * 6 };
	for ( const auto fragment : fragments ) document_size += fragment.size();

	json.reserve( document_size );
	std::string_view previous_path;
	bool first_path { true };
	for ( const auto& [ path, method, operation_id, operation ] : operations )
	{
		if ( first_path || path != previous_path )
		{
			if ( !first_path ) json += "},";

			json += openAPIQuote( path ) + ":{";
		}
		else
			json += ',';

		first_path = false;
		previous_path = path;
		json += openAPIQuote( method );
		json += ':';
		json += operation;
	}
	if ( !first_path ) json += '}';

	json += "},\"components\":{\"securitySchemes\":{";
	for ( std::size_t index {}; index < authentication.headers.size(); ++index )
	{
		if ( index ) json += ',';

		json += openAPIQuote( "api_key_header_" + openAPINumber( index ) )
		      + ":{\"type\":\"apiKey\",\"in\":\"header\",\"name\":" + openAPIQuote( authentication.headers[ index ] )
		      + "}";
	}
	if ( !authentication.query.empty() )
	{
		if ( !authentication.headers.empty() ) json += ',';

		json += "\"api_key_query\":{\"type\":\"apiKey\",\"in\":\"query\",\"name\":"
		      + openAPIQuote( authentication.query ) + "}";
	}
	json += "},\"schemas\":{";
	bool first_schema { true };
	std::string_view previous_schema;
	for ( const auto& [ name, schema, type_name ] : schemas )
	{
		if ( !first_schema && name == previous_schema ) continue;

		if ( !first_schema ) json += ',';

		first_schema = false;
		previous_schema = name;
		json += openAPIQuote( name );
		json += ':';
		json += schema;
	}
	json += "}}}";
	return json;
}

} // namespace idhan::http
