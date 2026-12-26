#pragma once

#include <flat_map>

#include "idhan/http/openapi/OpenAPISchemas.hpp"
#include "idhan/http/response/EmptyResponse.hpp"
#include "idhan/http/response/EncodedResponse.hpp"
#include "idhan/http/response/JsonResponse.hpp"

namespace idhan::http
{

template < typename T >
struct OpenAPIResponseTraits
{};

template < typename T, std::uint16_t Status >
struct OpenAPIResponseTraits< JsonResponse< T, Status > >
{
	static constexpr auto status { Status };
	static constexpr AnnotationText media_type { "application/json" };
	using Body = T;
};

template < typename Schema, AnnotationText Media, std::uint16_t Status >
struct OpenAPIResponseTraits< EncodedResponse< Schema, Media, Status > >
{
	static constexpr auto status { Status };
	static constexpr auto media_type { Media };
	using Body = Schema;
};

template < std::uint16_t Status >
struct OpenAPIResponseTraits< EmptyResponse< Status > >
{
	static constexpr auto status { Status };
	using Body = void;
};

template < typename T >
struct OpenAPITaskResult;

template < typename T >
struct OpenAPITaskResult< HTTPTask< T > >
{
	using Value = T;
};

using OpenAPIResponses = std::flat_map< std::string, std::vector< std::pair< std::string, std::string > > >;

template < typename T >
consteval void openAPIResponses( std::vector< OpenAPIComponent >& components, OpenAPIResponses& responses )
{
	using Traits = OpenAPIResponseTraits< T >;
	if constexpr ( VariantTraits< T >::value )
	{
		template for ( constexpr auto index : std::views::iota( std::size_t {}, std::variant_size_v< T > ) )
			openAPIResponses< std::variant_alternative_t< index, T > >( components, responses );
	}
	else if constexpr ( requires { Traits::status; } )
	{
		auto& alternatives { responses[ openAPINumber( Traits::status ) ] };
		if constexpr ( !std::same_as< typename Traits::Body, void > )
			alternatives.emplace_back(
				Traits::media_type.view(),
				openAPISchema< typename Traits::Body, SchemaDirection::output >( components ) );
	}
	else
		responses[ "default" ];
}

constexpr std::string openAPIResponseObjects( const OpenAPIResponses& responses )
{
	std::string json { "{" };
	bool first { true };
	for ( const auto& [ status, alternatives ] : responses )
	{
		if ( !first ) json += ',';

		first = false;
		json += openAPIQuote( status ) + ":{\"description\":"
		      + openAPIQuote( status == "default" ? "Custom handler response" : "HTTP " + status );
		if ( !alternatives.empty() )
		{
			std::flat_map< std::string, std::vector< std::string > > content;
			for ( const auto& [ media_type, schema ] : alternatives )
			{
				auto& schemas { content[ media_type ] };
				if ( std::ranges::find( schemas, schema ) == schemas.end() ) schemas.push_back( schema );
			}
			json += ",\"content\":{";
			bool first_media { true };
			for ( const auto& [ media_type, schemas ] : content )
			{
				if ( !first_media ) json += ',';

				first_media = false;
				json += openAPIQuote( media_type ) + ":{\"schema\":";
				if ( schemas.size() > 1 ) json += "{\"anyOf\":[";

				for ( std::size_t index {}; index < schemas.size(); ++index )
				{
					if ( index ) json += ',';

					json += schemas[ index ];
				}
				if ( schemas.size() > 1 ) json += "]}";

				json += '}';
			}
			json += '}';
		}
		json += '}';
	}
	return json + "}";
}

} // namespace idhan::http
