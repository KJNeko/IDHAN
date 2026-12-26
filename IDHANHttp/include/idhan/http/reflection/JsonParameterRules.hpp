#pragma once

#include <algorithm>
#include <ranges>

#include "idhan/http/reflection/JsonDocument.hpp"
#include "idhan/http/reflection/JsonTypeTraits.hpp"
#include "idhan/http/reflection/ReflectedFields.hpp"
#include "idhan/http/request/ParameterRules.hpp"

namespace idhan::http
{

inline void mergeJsonRule( std::vector< JsonParameterObject >& rules, JsonParameterObject rule )
{
	for ( auto& existing : rules )
	{
		if ( existing.path != rule.path ) continue;

		for ( auto& name : rule.names )
		{
			if ( std::ranges::find( existing.names, name ) == existing.names.end() )
				existing.names.push_back( std::move( name ) );
		}
		return;
	}
	rules.push_back( std::move( rule ) );
}

template < typename T >
std::vector< JsonParameterObject > jsonParameterRules( std::vector< std::string > path = {} )
{
	if constexpr ( OptionalTraits< T >::value )
		return jsonParameterRules< typename OptionalTraits< T >::Value >( std::move( path ) );
	else if constexpr ( VectorTraits< T >::value )
	{
		path.emplace_back( "*" );
		return jsonParameterRules< typename VectorTraits< T >::Value >( std::move( path ) );
	}
	else if constexpr ( VariantTraits< T >::value )
	{
		std::vector< JsonParameterObject > rules;
		template for ( constexpr auto index : std::views::iota( std::size_t {}, std::variant_size_v< T > ) )
		{
			for ( auto& rule : jsonParameterRules< std::variant_alternative_t< index, T > >( path ) )
				mergeJsonRule( rules, std::move( rule ) );
		}
		return rules;
	}
	else if constexpr ( std::is_aggregate_v< T > && !std::same_as< T, JsonDocument > )
	{
		std::vector< JsonParameterObject > rules;
		rules.push_back( { path, requestFieldNames< T >() } );
		template for ( constexpr auto member : reflectedFields< T >() )
		{
			auto nested_path { path };
			nested_path.emplace_back( requestFieldName< member >() );
			using Field = typename ReflectedField< member >::Type;
			for ( auto& rule : jsonParameterRules< Field >( std::move( nested_path ) ) )
				mergeJsonRule( rules, std::move( rule ) );
		}
		return rules;
	}
	else
		return {};
}

} // namespace idhan::http
