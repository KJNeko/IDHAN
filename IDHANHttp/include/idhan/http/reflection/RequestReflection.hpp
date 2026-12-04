#pragma once

#include <algorithm>

#include "idhan/http/reflection/JsonParameterRules.hpp"
#include "idhan/http/reflection/RequestBounds.hpp"

namespace idhan::http
{

template < typename T >
std::expected< T, ParseError > decodeJson( simdjson::dom::element element, std::string path = {} );

template < typename T, std::size_t Index = 0 >
std::expected< T, ParseError > decodeJsonVariant( const simdjson::dom::element element, const std::string& path )
{
	if constexpr ( Index == std::variant_size_v< T > )
		return std::unexpected( ParseError { path, path + " has no matching JSON representation" } );
	else
	{
		auto value_e { decodeJson< std::variant_alternative_t< Index, T > >( element, path ) };
		if ( value_e.has_value() )
		{
			auto& value { value_e.value() };
			return T { std::in_place_index< Index >, std::move( value ) };
		}

		return decodeJsonVariant< T, Index + 1 >( element, path );
	}
}

template < typename T >
std::expected< T, ParseError > decodeJson( const simdjson::dom::element element, std::string path )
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
		return decodeJsonVariant< T >( element, path );
	else
	{
		static_assert(
			std::is_aggregate_v< T > && !std::same_as< T, JsonDocument >, "Unsupported reflected JSON request type" );
		simdjson::dom::object object;
		if ( element.get_object().get( object ) != simdjson::SUCCESS ) return invalid();

		T result {};
		template for ( constexpr auto member : reflectedFields< T >() )
		{
			using Field = [:std::meta::type_of( member ):];
			constexpr auto name { requestFieldName< member >() };
			simdjson::dom::element field;
			const auto error { object.at_key( name ).get( field ) };
			if ( error == simdjson::NO_SUCH_FIELD )
			{
				if constexpr ( OptionalTraits< Field >::value )
					result.[:member:] = std::nullopt;
				else if constexpr ( !std::meta::has_default_member_initializer( member ) )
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
			if ( failedRequestBound< member >( result.[:member:] ) ) return invalid();
		}
		return result;
	}
}

template < typename T >
std::expected< T, ParseError > decodeParameters( const RequestParameters& parameters )
{
	T result {};
	template for ( constexpr auto member : reflectedFields< T >() )
	{
		using Field = [:std::meta::type_of( member ):];
		constexpr auto name { requestFieldName< member >() };
		auto value_e = [ &parameters, &result ]() -> std::expected< Field, ParseError >
		{
			if constexpr ( std::meta::has_default_member_initializer( member ) && !OptionalTraits< Field >::value )
			{
				const bool supplied {
					std::ranges::any_of( parameters.values(), []( const auto& value ) { return value.first == name; } )
				};
				if ( !supplied ) return result.[:member:];
			}
			if constexpr ( OptionalTraits< Field >::omits_empty )
			{
				auto field_e { parameters.optional< typename OptionalTraits< Field >::Value >( name ) };
				if ( !field_e.has_value() ) return std::unexpected( std::move( field_e.error() ) );

				return Field { std::move( field_e.value() ) };
			}
			else if constexpr ( OptionalTraits< Field >::value )
				return parameters.optional< typename OptionalTraits< Field >::Value >( name );
			else if constexpr ( VectorTraits< Field >::value )
				return parameters.vector< typename VectorTraits< Field >::Value >( name );
			else
				return parameters.scalar< Field >( name );
		}();
		if ( !value_e.has_value() ) return std::unexpected( std::move( value_e.error() ) );

		result.[:member:] = std::move( value_e.value() );
		const auto failed { failedRequestBound< member >( result.[:member:] ) };
		if ( failed )
			return std::unexpected(
				ParseError { std::string { name }, std::string { name } + " " + failed->requirement() } );
	}
	return result;
}

} // namespace idhan::http
