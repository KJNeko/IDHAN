#pragma once

#include <flat_map>

#include "idhan/http/openapi/OpenAPIAuthentication.hpp"
#include "idhan/http/openapi/OpenAPIResponses.hpp"
#include "idhan/http/response/ErrorResponse.hpp"
#include "idhan/http/routing/RequestArguments.hpp"
#include "idhan/http/routing/RouteAnnotations.hpp"

namespace idhan::http
{

struct OpenAPIOperation
{
	std::string path {};
	std::string method {};
	std::string json {};
	std::string operation_id {};
};

template < typename T >
consteval void openAPIQueryParameters(
	std::vector< OpenAPIComponent >& components,
	std::flat_map< std::string, std::string >& parameters )
{
	template for ( constexpr auto member : reflectedFields< T >() )
	{
		using Field = [:std::meta::type_of( member ):];
		const std::string name { requestFieldName< member >() };
		const auto schema { openAPIFieldSchema< member, SchemaDirection::input >( components ) };

		constexpr bool required { !OptionalTraits< Field >::value && !VectorTraits< Field >::value
			                      && !std::meta::has_default_member_initializer( member ) };
		std::string json { "{\"name\":" + openAPIQuote( name ) + ",\"in\":\"query\""
			               + ",\"required\":" + ( required ? "true" : "false" ) + ",\"schema\":" + schema };
		parameters[ "query:" + name ] = json + ",\"style\":\"form\",\"explode\":true}";
	}
}

constexpr std::string_view openAPIMethod( proxygen::HTTPMethod method )
{
	if ( method == proxygen::HTTPMethod::GET ) return "get";

	if ( method == proxygen::HTTPMethod::POST ) return "post";

	if ( method == proxygen::HTTPMethod::PATCH ) return "patch";

	if ( method == proxygen::HTTPMethod::DELETE ) return "delete";

	throw "Unsupported native route method";
}

constexpr std::string openAPISecurity( OpenAPIAuthentication authentication )
{
	std::string json { "[" };
	for ( std::size_t index {}; index < authentication.headers.size(); ++index )
	{
		if ( index ) json += ',';

		json += "{" + openAPIQuote( "api_key_header_" + openAPINumber( index ) ) + ":[]}";
	}
	if ( !authentication.query.empty() )
	{
		if ( !authentication.headers.empty() ) json += ',';

		json += "{\"api_key_query\":[]}";
	}
	return json + "]";
}

template < std::meta::info Function, std::meta::info EndpointAnnotation >
consteval OpenAPIOperation openAPIOperation(
	std::vector< OpenAPIComponent >& components,
	OpenAPIAuthentication authentication )
{
	using RawEndpointType = [:std::meta::type_of( EndpointAnnotation ):];
	using EndpointType = std::remove_cvref_t< RawEndpointType >;
	constexpr auto endpoint { std::meta::extract< EndpointType >( EndpointAnnotation ) };
	const std::string path { endpoint.path.view() };
	const std::string method { openAPIMethod( endpoint.method ) };
	using Arguments = typename HandlerArguments< decltype( &[:Function:] ) >::Tuple;
	using Task = [:std::meta::return_type_of( Function ):];
	using Result = typename OpenAPITaskResult< Task >::Value;
	std::flat_map< std::string, std::string > parameters;
	std::size_t offset {};
	while ( ( offset = path.find( '{', offset ) ) != std::string::npos )
	{
		const auto end { path.find( '}', offset ) };
		if ( end == std::string::npos ) throw "Unclosed OpenAPI path capture";

		const auto name { path.substr( offset + 1, end - offset - 1 ) };
		parameters[ "path:" + name ] = "{\"name\":" + openAPIQuote( name )
		                             + ",\"in\":\"path\",\"required\":true,\"schema\":{\"type\":\"string\"}}";
		offset = end + 1;
	}
	std::string request_body;
	template for ( constexpr auto index : std::views::iota( std::size_t {}, std::tuple_size_v< Arguments > ) )
	{
		using Argument = std::tuple_element_t< index, Arguments >;
		using Traits = RequestArgumentTraits< Argument >;
		using Source = RequestArgumentSource;
		if constexpr ( Traits::source == Source::query )
			openAPIQueryParameters< typename Traits::Value >( components, parameters );
		else if constexpr ( Traits::source == Source::jsonBody )
			request_body = "{\"required\":true,\"content\":{\"application/json\":{\"schema\":"
			             + openAPISchema< typename Traits::Value, SchemaDirection::input >( components ) + "}}}";
	}
	OpenAPIResponses responses;
	openAPIResponses< Result >( components, responses );
	std::string extra;
	std::vector< std::string > groups;
	std::string operation_id { method + "_" };
	for ( const auto character : path )
		operation_id += ( character >= 'a' && character <= 'z' ) || ( character >= 'A' && character <= 'Z' )
		                     || ( character >= '0' && character <= '9' ) ?
		                    character :
		                    '_';

	template for ( constexpr auto annotation : std::define_static_array( std::meta::annotations_of( Function ) ) )
	{
		using RawOption = [:std::meta::type_of( annotation ):];
		using Option = std::remove_cvref_t< RawOption >;
		constexpr auto option { std::meta::extract< Option >( annotation ) };
		if constexpr ( isAnnotationSpecialization( annotation, ^^Validation ) )
		{
			using Rule = typename Option::PathValidation;
			const std::string name { option.parameter_name.view() };
			const std::string key { "path:" + name };
			if ( !parameters.contains( key ) ) throw "Validation annotation has no matching route placeholder";

			std::string schema { openAPISchema< typename Rule::Value, SchemaDirection::input >( components ) };
			if constexpr ( Rule::positive ) schema = openAPIMinimumSchema< typename Rule::Value >( 1 );

			parameters[ key ] = "{\"name\":" + openAPIQuote( name )
			                  + ",\"in\":\"path\",\"required\":true,\"schema\":" + schema + "}";
		}

		if constexpr ( isAnnotationSpecialization( annotation, ^^Input ) )
		{
			request_body = "{\"required\":true,\"x-idhan-custom-parser\":true,\"content\":{"
			             + openAPIQuote( option.input_media_type.view() ) + ":{\"schema\":"
			             + openAPISchema< typename Option::BodySchema, SchemaDirection::custom >( components ) + "}}}";
		}
		if constexpr ( std::same_as< Option, Summary > )
			extra += ",\"summary\":" + openAPIQuote( option.summary.view() );

		if constexpr ( std::same_as< Option, Description > )
			extra += ",\"description\":" + openAPIQuote( option.description.view() );

		if constexpr ( std::same_as< Option, Group > )
		{
			const std::string name { option.name.view() };
			if ( name.empty() ) throw "An OpenAPI group must have a name";

			if ( std::ranges::find( groups, name ) == groups.end() ) groups.push_back( name );
		}

		if constexpr ( isAnnotationSpecialization( annotation, ^^Output ) )
		{
			responses[ openAPINumber( option.response_status ) ].emplace_back(
				"application/json", openAPISchema< typename Option::Body, SchemaDirection::output >( components ) );
		}
	}
	constexpr bool is_public { !std::meta::annotations_of_with_type( Function, ^^Public ).empty() };
	const auto error_schema { openAPISchema< ErrorResponse, SchemaDirection::output >( components ) };
	responses[ "400" ].emplace_back( "application/json", error_schema );
	responses[ "500" ].emplace_back( "application/json", error_schema );
	if constexpr ( !is_public )
	{
		if ( !authentication.headers.empty() || !authentication.query.empty() )
			responses[ "401" ].emplace_back( "application/json", error_schema );
	}

	if ( !groups.empty() )
	{
		extra += ",\"tags\":[";
		bool first_group { true };
		for ( const auto& name : groups )
		{
			if ( !first_group ) extra += ',';

			first_group = false;
			extra += openAPIQuote( name );
		}
		extra += ']';
	}

	std::string json { "{\"operationId\":" + openAPIQuote( operation_id ) + extra
		               + ",\"security\":" + ( is_public ? "[]" : openAPISecurity( authentication ) ) };
	json += ",\"parameters\":[";
	bool first { true };
	for ( const auto& [ key, parameter ] : parameters )
	{
		if ( !first ) json += ',';

		first = false;
		json += parameter;
	}
	json += ']';
	if ( !request_body.empty() ) json += ",\"requestBody\":" + request_body;

	if ( method == "get" ) json += ",\"x-idhan-implicit-head\":true";

	json += ",\"responses\":" + openAPIResponseObjects( responses ) + "}";
	return { path, method, std::move( json ), std::move( operation_id ) };
}

} // namespace idhan::http
