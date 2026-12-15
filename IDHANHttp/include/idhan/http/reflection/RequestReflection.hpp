#pragma once

#include <ranges>

#include "idhan/http/reflection/JsonParameterRules.hpp"
#include "idhan/http/reflection/RequestBounds.hpp"

namespace idhan::http
{

template < typename T >
std::expected< T, ParseError > decodeJson( const simdjson::dom::element element, std::string path = {} )
{
	const auto invalid = [ &path ]
	{ return std::unexpected( ParseError { path, path + " has an invalid JSON value" } ); };
	if constexpr ( OptionalTraits< T >::value )
	{
		if constexpr ( !OptionalTraits< T >::omits_empty )
		{
			if ( element.is_null() ) return T {};
		}
		auto value_e { decodeJson< typename OptionalTraits< T >::Value >( element, path ) };
		if ( !value_e.has_value() ) return std::unexpected( std::move( value_e.error() ) );

		return T { std::in_place, std::move( value_e.value() ) };
	}
	else if constexpr ( std::same_as< T, std::string > )
	{
		std::string_view value;
		if ( element.get_string().get( value ) != simdjson::SUCCESS ) return invalid();

		return std::string { value };
	}
	else if constexpr ( std::same_as< T, bool > )
	{
		bool value {};
		if ( element.get_bool().get( value ) != simdjson::SUCCESS ) return invalid();

		return value;
	}
	else if constexpr ( std::integral< T > )
	{
		using Wide = std::conditional_t< std::is_signed_v< T >, std::int64_t, std::uint64_t >;
		Wide value {};
		if ( element.get< Wide >().get( value ) != simdjson::SUCCESS ) return invalid();

		if ( !std::in_range< T >( value ) ) return invalid();

		return static_cast< T >( value );
	}
	else if constexpr ( VectorTraits< T >::value )
	{
		simdjson::dom::array array;
		if ( element.get_array().get( array ) != simdjson::SUCCESS ) return invalid();

		T result;
		for ( const auto item : array )
		{
			auto value_e {
				decodeJson< typename VectorTraits< T >::Value >( item, path + "/" + std::to_string( result.size() ) )
			};
			if ( !value_e.has_value() ) return std::unexpected( std::move( value_e.error() ) );

			result.push_back( std::move( value_e.value() ) );
		}
		return result;
	}
	else if constexpr ( MapTraits< T >::value )
	{
		simdjson::dom::object object;
		if ( element.get_object().get( object ) != simdjson::SUCCESS ) return invalid();

		T result;
		for ( const auto field : object )
		{
			auto value_e {
				decodeJson< typename MapTraits< T >::Value >( field.value, path + "/" + std::string { field.key } )
			};
			if ( !value_e.has_value() ) return std::unexpected( std::move( value_e.error() ) );

			auto& value { value_e.value() };
			const bool inserted { result.emplace( field.key, std::move( value ) ).second };
			if ( !inserted ) return invalid();
		}

		return result;
	}
	else if constexpr ( VariantTraits< T >::value )
	{
		template for ( constexpr auto index : std::views::iota( std::size_t {}, std::variant_size_v< T > ) )
		{
			auto value { decodeJson< std::variant_alternative_t< index, T > >( element, path ) };
			if ( value ) return T { std::in_place_index< index >, std::move( *value ) };
		}
		return std::unexpected( ParseError { path, path + " has no matching JSON representation" } );
	}
	else
	{
		static_assert(
			std::is_aggregate_v< T > && !std::same_as< T, JsonDocument >, "Unsupported reflected JSON request type" );
		simdjson::dom::object object;
		if ( element.get_object().get( object ) != simdjson::SUCCESS ) return invalid();

		T result {};
		template for ( constexpr auto member : reflectedFields< T >() )
		{
			using Field = typename ReflectedField< member >::Type;
			constexpr auto name { requestFieldName< member >() };
			simdjson::dom::element field;
			const auto error { object.at_key( name ).get( field ) };
			if ( error == simdjson::NO_SUCH_FIELD )
			{
				if constexpr ( OptionalTraits< Field >::value )
					result.[:member:] = std::nullopt;
				else if constexpr ( ReflectedField< member >::required_json_input )
					return std::unexpected(
						ParseError { std::string { name }, path + "/" + std::string { name } + " is required" } );
			}
			else
			{
				if ( error != simdjson::SUCCESS ) return invalid();

				auto value_e { decodeJson< Field >( field, path + "/" + std::string { name } ) };
				if ( !value_e.has_value() ) return std::unexpected( std::move( value_e.error() ) );

				result.[:member:] = std::move( value_e.value() );
			}
			if ( const auto failed = failedRequestBound< member >( result.[:member:] ) )
			{
				const auto field_path { path + "/" + std::string { name } };
				return std::unexpected( ParseError { field_path, field_path + " " + failed->requirement() } );
			}
		}
		return result;
	}
}

template < typename T >
std::expected< T, ParseError > decodeParameters( const RequestParameters& parameters )
{
	const auto query { parameters.query() };
	T result {};
	template for ( constexpr auto member : reflectedFields< T >() )
	{
		using Field = typename ReflectedField< member >::Type;
		constexpr auto name { requestFieldName< member >() };
		if constexpr ( VectorTraits< Field >::value )
		{
			auto values { query.vector< typename VectorTraits< Field >::Value >( name ) };
			if ( !values ) return std::unexpected( std::move( values.error() ) );

			if ( !values->empty() ) result.[:member:] = std::move( *values );
		}
		else if constexpr ( OptionalTraits< Field >::value )
		{
			auto value { query.optional< typename OptionalTraits< Field >::Value >( name ) };
			if ( !value ) return std::unexpected( std::move( value.error() ) );

			result.[:member:] = Field { std::move( *value ) };
		}
		else
		{
			auto value { query.optional< Field >( name ) };
			if ( !value ) return std::unexpected( std::move( value.error() ) );

			if ( *value )
				result.[:member:] = std::move( **value );
			else if constexpr ( ReflectedField< member >::required_query )
				return std::unexpected( ParseError { std::string { name }, "is required" } );
		}

		const auto failed { failedRequestBound< member >( result.[:member:] ) };
		if ( failed )
			return std::unexpected(
				ParseError { std::string { name }, std::string { name } + " " + failed->requirement() } );
	}
	return result;
}

} // namespace idhan::http
