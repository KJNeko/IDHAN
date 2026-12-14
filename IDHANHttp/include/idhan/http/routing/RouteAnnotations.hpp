#pragma once

#include <meta>
#include <stdexcept>
#include <utility>

#include "idhan/http/openapi/RouteDocumentation.hpp"
#include "idhan/http/reflection/JsonParameterRules.hpp"
#include "idhan/http/request/PathValidation.hpp"
#include "idhan/http/routing/RouteSpec.hpp"

namespace idhan::http
{

struct Endpoint
{
	proxygen::HTTPMethod method;
	AnnotationText path;
};

template < proxygen::HTTPMethod Method >
struct MethodEndpoint
{
	static constexpr auto method { Method };
	AnnotationText path;
};

using Get = MethodEndpoint< proxygen::HTTPMethod::GET >;
using Post = MethodEndpoint< proxygen::HTTPMethod::POST >;

struct WebSocketEndpoint
{
	AnnotationText path;
};

consteval bool isEndpointAnnotation( const std::meta::info annotation )
{
	const auto type { std::meta::dealias( std::meta::remove_cvref( std::meta::type_of( annotation ) ) ) };
	if ( type == ^^Endpoint ) return true;

	if ( type == std::meta::dealias( ^^Get ) ) return true;

	return type == std::meta::dealias( ^^Post );
}

consteval bool isWebSocketEndpointAnnotation( const std::meta::info annotation )
{
	return std::meta::dealias( std::meta::remove_cvref( std::meta::type_of( annotation ) ) ) == ^^WebSocketEndpoint;
}

consteval bool isAnnotationSpecialization( const std::meta::info annotation, const std::meta::info annotation_template )
{
	const auto type { std::meta::dealias( std::meta::remove_cvref( std::meta::type_of( annotation ) ) ) };
	if ( !std::meta::has_template_arguments( type ) ) return false;

	return std::meta::template_of( type ) == annotation_template;
}

template < typename T >
struct Input
{
	using BodySchema = T;
	AnnotationText input_media_type;

	consteval Input( const std::string_view media_type = "application/json" ) : input_media_type { media_type }
	{
		if ( media_type.empty() ) throw "Input media type must not be empty";
	}

	static void declare( ParameterRules& rules )
	{
		if constexpr ( std::same_as< T, RequestBody > )
			rules.json.clear();
		else
			rules.json = jsonParameterRules< T >();
	}
};

template < typename Rule >
struct Validation
{
	using PathValidation = Rule;
	AnnotationText parameter_name;

	template < typename Dependency >
	void configure( RouteMetadata& metadata, Dependency& ) const
	{
		for ( auto& parameter : metadata.path_parameters )
		{
			if ( parameter.name != parameter_name.view() ) continue;

			parameter.validate = [ name = std::string { parameter_name.view() } ]( const std::string_view text )
			{ return Rule::validate( name, text ); };
			return;
		}
		throw std::invalid_argument( "Validation annotation has no matching route placeholder" );
	}
};

template < typename Factory >
struct Before
{
	Factory factory;

	template < typename Dependency >
	void configure( RouteMetadata& metadata, Dependency& dependency ) const
	{
		metadata.before_body.push_back( factory( dependency ) );
	}
};

template < typename Factory >
Before( Factory ) -> Before< Factory >;

struct Public
{};

struct UnrestrictedParameters
{};

} // namespace idhan::http
