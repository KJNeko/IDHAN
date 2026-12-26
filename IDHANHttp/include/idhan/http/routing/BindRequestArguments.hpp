#pragma once

#include <ranges>

#include "idhan/http/reflection/RequestReflection.hpp"
#include "idhan/http/routing/RequestArguments.hpp"
#include "idhan/http/routing/RouteSpec.hpp"

namespace idhan::http
{

[[nodiscard]] std::expected< simdjson::dom::element, ParseError > parseReflectedJsonBody(
	RequestContext&,
	simdjson::dom::parser& );
[[nodiscard]] std::vector< PathParameter > reflectedPathParameters( std::string_view path );

template < typename Argument >
void declareRequestArgument( RouteMetadata& metadata )
{
	using Traits = RequestArgumentTraits< Argument >;
	if constexpr ( Traits::source == RequestArgumentSource::query )
		metadata.parameters->query = requestFieldNames< typename Traits::Value >();
	else if constexpr ( Traits::source == RequestArgumentSource::jsonBody )
		metadata.parameters->json = jsonParameterRules< typename Traits::Value >();
}

template < typename Argument >
std::expected< Argument, ParseError > decodeRequestArgument( RequestContext& context )
{
	using Traits = RequestArgumentTraits< Argument >;
	if constexpr ( Traits::source == RequestArgumentSource::jsonBody )
	{
		using T = typename Traits::Value;
		simdjson::dom::parser parser;
		auto document_e { parseReflectedJsonBody( context, parser ) };
		if ( !document_e.has_value() ) return std::unexpected( std::move( document_e.error() ) );

		const auto& document { document_e.value() };
		auto value_e { decodeJson< T >( document ) };
		if ( !value_e.has_value() ) return std::unexpected( std::move( value_e.error() ) );

		return Argument { std::move( value_e.value() ) };
	}
	else
	{
		using T = typename Traits::Value;
		auto parameters_e { RequestParameters::parseQuery( context.message().getQueryStringAsStringPiece() ) };
		if ( !parameters_e.has_value() ) return std::unexpected( std::move( parameters_e.error() ) );

		const auto& parameters { parameters_e.value() };
		auto value_e { decodeParameters< T >( parameters ) };
		if ( !value_e.has_value() ) return std::unexpected( std::move( value_e.error() ) );

		return Argument { std::move( value_e.value() ) };
	}
}

template < typename Argument >
using DecodedArgument = std::conditional_t<
	RequestArgumentTraits< Argument >::source == RequestArgumentSource::injected,
	std::monostate,
	Argument >;

template < typename Arguments >
struct DecodedArguments;

template < typename... Args >
struct DecodedArguments< std::tuple< Args... > >
{
	using Tuple = std::tuple< DecodedArgument< Args >... >;
	template < RequestArgumentSource Source >
	static constexpr auto count { ( ( RequestArgumentTraits< Args >::source == Source ) + ... + 0 ) };

	static_assert(
		count< RequestArgumentSource::jsonBody > <= 1,
		"An endpoint may consume the request body only once" );
	static_assert( count< RequestArgumentSource::query > <= 1, "Use one Query request structure per endpoint" );
	static_assert(
		( ( std::same_as< Args, RequestContext > ? 1 : 0 ) + ... + 0 ) <= 1,
		"An endpoint can own only one RequestContext" );
};

template < typename Arguments >
std::expected< typename DecodedArguments< Arguments >::Tuple, ParseError > decodeRequestArguments(
	RequestContext& context )
{
	typename DecodedArguments< Arguments >::Tuple arguments;
	template for ( constexpr auto index : std::views::iota( std::size_t {}, std::tuple_size_v< Arguments > ) )
	{
		using Argument = std::tuple_element_t< index, Arguments >;
		if constexpr ( RequestArgumentTraits< Argument >::source != RequestArgumentSource::injected )
		{
			auto argument_e { decodeRequestArgument< Argument >( context ) };
			if ( !argument_e.has_value() ) return std::unexpected( std::move( argument_e.error() ) );

			std::get< index >( arguments ) = std::move( argument_e.value() );
		}
	}
	return arguments;
}

} // namespace idhan::http
