#pragma once

#include "idhan/http/response/ReflectedResponses.hpp"
#include "idhan/http/routing/BindRequestArguments.hpp"
#include "idhan/http/routing/RouteAnnotations.hpp"
#include "idhan/http/routing/RouteDiscovery.hpp"

namespace idhan::http
{

template < typename Argument, typename Stored, typename Dependency >
decltype( auto ) reflectedBoundArgument( Stored& argument, RequestContext& context, Dependency& dependency )
{
	if constexpr ( std::same_as< Argument, RequestContext > )
		return std::move( context );
	else if constexpr ( std::same_as< Argument, Dependency& > )
		return dependency;
	else
	{
		static_assert(
			RequestArgumentTraits< Argument >::source != RequestArgumentSource::injected,
			"Unsupported endpoint argument" );
		return std::move( argument );
	}
}

template < auto Handler, typename Arguments, typename Dependency, std::size_t... Index >
auto invokeDecoded(
	Dependency& dependency,
	RequestContext& context,
	typename DecodedArguments< Arguments >::Tuple& arguments,
	std::index_sequence< Index... > )
{
	return Handler(
		reflectedBoundArgument< std::tuple_element_t< Index, Arguments > >(
			std::get< Index >( arguments ), context, dependency )... );
}

template < auto Handler, typename Arguments, typename Dependency >
HTTPTask< Response > invokeReflected( Dependency* dependency, RequestContext context )
{
	auto arguments_e { decodeRequestArguments< Arguments >( context ) };
	if ( !arguments_e.has_value() )
		co_return Response::error( arguments_e.error().status, std::move( arguments_e.error().message ) );

	auto& arguments { arguments_e.value() };
	auto response { co_await invokeDecoded< Handler, Arguments >(
		*dependency, context, arguments, std::make_index_sequence< std::tuple_size_v< Arguments > > {} ) };
	co_return serializeResponse( std::move( response ) );
}

template < std::meta::info Function, std::meta::info Annotation, typename Dependency >
RouteDefinition reflectedRoute(
	Dependency& dependency,
	std::vector< RequestValidation > validations = {},
	std::vector< std::string > common_query = {} )
{
	using RawEndpointType = [:std::meta::type_of( Annotation ):];
	using EndpointType = std::remove_cvref_t< RawEndpointType >;
	constexpr auto endpoint { std::meta::extract< EndpointType >( Annotation ) };
	constexpr auto handler { &[:Function:] };
	using Arguments = typename HandlerArguments< decltype( +handler ) >::Tuple;
	RouteMetadata metadata {
		endpoint.method,
		std::string { endpoint.path.view() },
		reflectedPathParameters( endpoint.path.view() ),
		std::move( validations ),
		ParameterRules {}
	};
	if constexpr ( !std::meta::annotations_of_with_type( Function, ^^Public ).empty() ) metadata.before_body.clear();

	template for ( constexpr auto index : std::views::iota( std::size_t {}, std::tuple_size_v< Arguments > ) )
		declareRequestArgument< std::tuple_element_t< index, Arguments > >( metadata );

	template for ( constexpr auto annotation : std::define_static_array( std::meta::annotations_of( Function ) ) )
	{
		using RawOption = [:std::meta::type_of( annotation ):];
		using Option = std::remove_cvref_t< RawOption >;
		constexpr auto option { std::meta::extract< Option >( annotation ) };
		if constexpr ( isAnnotationSpecialization( annotation, ^^Input ) )
			option.declare( metadata.parameters.value() );

		if constexpr (
			isAnnotationSpecialization( annotation, ^^Validation )
		    || isAnnotationSpecialization( annotation, ^^Before ) )
			option.configure( metadata, dependency );
	}
	for ( auto& name : common_query )
	{
		if ( std::ranges::find( metadata.parameters->query, name ) == metadata.parameters->query.end() )
			metadata.parameters->query.push_back( std::move( name ) );
	}
	if constexpr ( !std::meta::annotations_of_with_type( Function, ^^UnrestrictedParameters ).empty() )
		metadata.parameters.reset();

	return { std::move( metadata ),
	         [ dependency = &dependency ]( RequestContext context )
	         { return invokeReflected< handler, Arguments >( dependency, std::move( context ) ); } };
}

template < std::meta::info MemberSnapshot, typename Dependency >
std::vector< RouteDefinition > reflectedRoutes(
	Dependency& dependency,
	std::vector< RequestValidation > validations = {},
	std::vector< std::string > common_query = {} )
{
	std::vector< RouteDefinition > routes;
	template for ( constexpr auto member : [:MemberSnapshot:] )
	{
		template for ( constexpr auto annotation : std::define_static_array( std::meta::annotations_of( member ) ) )
		{
			if constexpr ( isEndpointAnnotation( annotation ) )
				routes.push_back( reflectedRoute< member, annotation >( dependency, validations, common_query ) );
		}
	}
	return routes;
}

} // namespace idhan::http
