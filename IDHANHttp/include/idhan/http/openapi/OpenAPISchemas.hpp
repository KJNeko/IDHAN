#pragma once

#include <concepts>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <vector>

#include "idhan/http/openapi/OpenAPIComponent.hpp"
#include "idhan/http/openapi/OpenAPIJson.hpp"
#include "idhan/http/openapi/RouteDocumentation.hpp"
#include "idhan/http/reflection/JsonDocument.hpp"
#include "idhan/http/reflection/JsonTypeTraits.hpp"
#include "idhan/http/reflection/ReflectedFields.hpp"
#include "idhan/http/reflection/RequestBounds.hpp"
#include "idhan/http/request/RequestContext.hpp"

namespace idhan::http
{

enum class SchemaDirection
{
	input,
	output,
	custom
};

template < typename T, SchemaDirection Direction >
consteval std::string openAPISchema( std::vector< OpenAPIComponent >& components );

template < typename T >
consteval std::string openAPIBoundedSchema(
	const std::optional< std::int64_t > minimum,
	const std::optional< std::int64_t > maximum )
{
	if constexpr ( OptionalTraits< T >::omits_empty )
		return openAPIBoundedSchema< typename OptionalTraits< T >::Value >( minimum, maximum );
	else if constexpr ( OptionalTraits< T >::value )
		return "{\"anyOf\":[" + openAPIBoundedSchema< typename OptionalTraits< T >::Value >( minimum, maximum )
		     + ",{\"type\":\"null\"}]}";
	else if constexpr ( VectorTraits< T >::value )
	{
		const std::string items { openAPIBoundedSchema< typename VectorTraits< T >::Value >( minimum, maximum ) };
		return "{\"type\":\"array\",\"items\":" + items + "}";
	}
	else
	{
		static_assert( std::is_arithmetic_v< T > && !std::same_as< T, bool > );
		std::string schema { std::integral< T > ? "{\"type\":\"integer\"" : "{\"type\":\"number\"" };
		if constexpr ( std::integral< T > )
		{
			constexpr std::int64_t type_minimum {
				std::signed_integral< T > ? static_cast< std::int64_t >( std::numeric_limits< T >::lowest() ) : 0
			};
			constexpr std::int64_t type_maximum {
				std::cmp_less_equal( std::numeric_limits< T >::max(), std::numeric_limits< std::int64_t >::max() ) ?
					static_cast< std::int64_t >( std::numeric_limits< T >::max() ) :
					std::numeric_limits< std::int64_t >::max()
			};

			schema += ",\"minimum\":" + openAPINumber( std::max( minimum.value_or( type_minimum ), type_minimum ) );
			if ( maximum )
				schema += ",\"maximum\":" + openAPINumber( std::min( maximum.value(), type_maximum ) );
			else
				schema += ",\"maximum\":" + openAPINumber( std::numeric_limits< T >::max() );
		}
		else
		{
			if ( minimum ) schema += ",\"minimum\":" + openAPINumber( minimum.value() );

			if ( maximum ) schema += ",\"maximum\":" + openAPINumber( maximum.value() );
		}

		return schema + "}";
	}
}

template < std::meta::info Member, SchemaDirection Direction >
consteval std::string openAPIFieldSchema( std::vector< OpenAPIComponent >& components )
{
	using Field = typename ReflectedField< Member >::Type;
	constexpr auto bounds { requestMemberBounds< Member >() };
	if constexpr ( bounds.empty() )
		return openAPISchema< Field, Direction >( components );
	else
	{
		std::optional< std::int64_t > minimum;
		std::optional< std::int64_t > maximum;
		for ( const auto bound : bounds )
		{
			switch ( bound.kind )
			{
				case RequestBound::Kind::minimum:
					minimum = std::max( minimum.value_or( bound.value ), bound.value );
					break;
				case RequestBound::Kind::maximum:
					maximum = std::min( maximum.value_or( bound.value ), bound.value );
					break;
			}
		}
		return openAPIBoundedSchema< Field >( minimum, maximum );
	}
}

template < typename T >
consteval std::string openAPIMinimumSchema( const std::int64_t minimum )
{
	return openAPIBoundedSchema< T >( minimum, std::nullopt );
}

template < typename T, SchemaDirection Direction >
consteval std::string openAPIComponentName()
{
	std::string name;
	template for ( constexpr auto annotation : std::define_static_array( std::meta::annotations_of( ^^T ) ) )
	{
		using RawAnnotation = [:std::meta::type_of( annotation ):];
		using Annotation = std::remove_cvref_t< RawAnnotation >;
		if constexpr ( std::same_as< Annotation, SchemaName > )
			name = std::meta::extract< Annotation >( annotation ).schema_name.view();
	}
	if ( name.empty() )
	{
		for ( const auto character : std::meta::display_string_of( ^^T ) )
		{
			const bool letter { ( character >= 'a' && character <= 'z' ) || ( character >= 'A' && character <= 'Z' ) };
			const bool digit { character >= '0' && character <= '9' };
			name += letter || digit || character == '_' ? character : '_';
		}
	}
	if constexpr ( Direction == SchemaDirection::input )
		name += "_Input";
	else if constexpr ( Direction == SchemaDirection::output )
		name += "_Output";
	else
		name += "_Custom";
	return name;
}

template < typename T, SchemaDirection Direction >
consteval std::string openAPIAggregate( std::vector< OpenAPIComponent >& components )
{
	const auto name { openAPIComponentName< T, Direction >() };
	const auto reference { "{\"$ref\":" + openAPIQuote( "#/components/schemas/" + name ) + "}" };
	for ( const auto& component : components )
	{
		if ( component.name != name ) continue;

		if ( component.type_name != std::meta::display_string_of( ^^T ) ) throw "Conflicting OpenAPI component types";

		return reference;
	}
	const auto component_index { components.size() };
	components.push_back( { name, {}, std::string { std::meta::display_string_of( ^^T ) } } );
	std::string properties;
	std::string required;
	template for ( constexpr auto member : reflectedFields< T >() )
	{
		using Field = ReflectedField< member >;
		constexpr auto field_name { requestFieldName< member >() };
		if ( !properties.empty() ) properties += ',';

		const auto schema { openAPIFieldSchema< member, Direction >( components ) };

		properties += openAPIQuote( field_name ) + ":" + schema;
		constexpr bool is_required { ( Direction == SchemaDirection::output && Field::required_json_output )
			                         || ( Direction == SchemaDirection::input && Field::required_json_input ) };
		if constexpr ( is_required )
		{
			if ( !required.empty() ) required += ',';

			required += openAPIQuote( field_name );
		}
	}
	std::string schema { "{\"type\":\"object\",\"properties\":{" + properties + "}" };
	if ( !required.empty() ) schema += ",\"required\":[" + required + "]";

	if constexpr ( Direction == SchemaDirection::custom ) schema += ",\"x-idhan-custom-parser\":true";

	schema += '}';
	components[ component_index ].json = std::move( schema );
	return reference;
}

template < typename T, SchemaDirection Direction >
consteval std::string openAPISchema( std::vector< OpenAPIComponent >& components )
{
	if constexpr ( std::same_as< T, RequestBody > )
		return "{\"type\":\"string\",\"format\":\"binary\"}";
	else if constexpr ( std::same_as< T, JsonDocument > )
		return "{}";
	else if constexpr ( OptionalTraits< T >::omits_empty )
		return openAPISchema< typename OptionalTraits< T >::Value, Direction >( components );
	else if constexpr ( OptionalTraits< T >::value )
		return "{\"anyOf\":[" + openAPISchema< typename OptionalTraits< T >::Value, Direction >( components )
		     + ",{\"type\":\"null\"}]}";
	else if constexpr ( VectorTraits< T >::value )
		return "{\"type\":\"array\",\"items\":"
		     + openAPISchema< typename VectorTraits< T >::Value, Direction >( components ) + "}";
	else if constexpr ( VariantTraits< T >::value )
	{
		std::string alternatives;
		template for ( constexpr auto index : std::views::iota( std::size_t {}, std::variant_size_v< T > ) )
		{
			if ( !alternatives.empty() ) alternatives += ',';

			alternatives += openAPISchema< std::variant_alternative_t< index, T >, Direction >( components );
		}
		return "{\"anyOf\":[" + alternatives + "]}";
	}
	else if constexpr ( MapTraits< T >::value )
		return "{\"type\":\"object\",\"additionalProperties\":"
		     + openAPISchema< typename MapTraits< T >::Value, Direction >( components ) + "}";
	else if constexpr ( std::same_as< T, bool > )
		return "{\"type\":\"boolean\"}";
	else if constexpr ( std::integral< T > )
		return "{\"type\":\"integer\",\"minimum\":" + openAPINumber( std::numeric_limits< T >::min() )
		     + ",\"maximum\":" + openAPINumber( std::numeric_limits< T >::max() ) + "}";
	else if constexpr ( std::floating_point< T > )
		return "{\"type\":\"number\"}";
	else if constexpr ( std::same_as< T, std::string > )
		return "{\"type\":\"string\"}";
	else if constexpr ( std::is_enum_v< T > )
	{
		std::string values;
		template for ( constexpr auto enumerator : std::define_static_array( std::meta::enumerators_of( ^^T ) ) )
		{
			if ( !values.empty() ) values += ',';

			values += openAPIQuote( std::meta::identifier_of( enumerator ) );
		}
		return "{\"type\":\"string\",\"enum\":[" + values + "]}";
	}
	else
	{
		static_assert( std::is_aggregate_v< T >, "Unsupported reflected OpenAPI schema type" );
		return openAPIAggregate< T, Direction >( components );
	}
}

} // namespace idhan::http
