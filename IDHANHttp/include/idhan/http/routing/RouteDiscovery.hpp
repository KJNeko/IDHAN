#pragma once

#include <algorithm>
#include <meta>
#include <string_view>
#include <utility>
#include <vector>

#include "idhan/http/routing/RouteAnnotations.hpp"

namespace idhan::http
{

consteval bool hasEndpointAnnotation( const std::meta::info function )
{
	for ( const auto annotation : std::meta::annotations_of( function ) )
	{
		if ( isEndpointAnnotation( annotation ) || isWebSocketEndpointAnnotation( annotation ) ) return true;
	}
	return false;
}

consteval std::vector< std::meta::info > reflectedRouteFunctions( std::meta::info scope )
{
	std::vector< std::pair< std::string_view, std::meta::info > > named;
	for ( const auto member : std::meta::members_of( scope, std::meta::access_context::current() ) )
	{
		if ( std::meta::is_namespace( member ) && !std::meta::is_namespace_alias( member ) )
		{
			for ( const auto function : reflectedRouteFunctions( member ) )
				named.emplace_back( std::meta::display_string_of( function ), function );
		}
		else if ( std::meta::is_function( member ) )
		{
			if ( !hasEndpointAnnotation( member ) ) continue;

			if ( std::meta::has_internal_linkage( member ) )
				throw "Header routes must have external linkage; use inline definitions or external declarations";

			named.emplace_back( std::meta::display_string_of( member ), member );
		}
	}
	std::ranges::sort( named, {}, &decltype( named )::value_type::first );
	std::vector< std::meta::info > functions;
	for ( const auto& entry : named ) functions.push_back( entry.second );

	return functions;
}

} // namespace idhan::http
