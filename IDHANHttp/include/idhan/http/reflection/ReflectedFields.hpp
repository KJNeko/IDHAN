#pragma once

#include <meta>
#include <string>
#include <string_view>
#include <vector>

#include "idhan/http/reflection/AnnotationText.hpp"
#include "idhan/http/reflection/JsonTypeTraits.hpp"

namespace idhan::http
{

struct Name
{
	AnnotationText value;
};

template < typename T >
consteval auto reflectedFields()
{
	return std::define_static_array(
		std::meta::nonstatic_data_members_of( ^^T, std::meta::access_context::current() ) );
}

template < std::meta::info Member >
struct ReflectedField
{
	using Type = [:std::meta::type_of( Member ):];
	static constexpr bool has_default { std::meta::has_default_member_initializer( Member ) };
	static constexpr bool required_json_input { !OptionalTraits< Type >::value && !has_default };
	static constexpr bool required_query { required_json_input && !VectorTraits< Type >::value };
	static constexpr bool required_json_output { !OptionalTraits< Type >::omits_empty };
};

template < std::meta::info Member >
consteval std::string_view requestFieldName()
{
	const auto names { std::meta::annotations_of_with_type( Member, ^^Name ) };
	if ( !names.empty() ) return std::meta::extract< Name >( names.front() ).value.view();

	return std::meta::identifier_of( Member );
}

template < typename T >
std::vector< std::string > requestFieldNames()
{
	std::vector< std::string > names;
	template for ( constexpr auto member : reflectedFields< T >() )
	{
		names.emplace_back( requestFieldName< member >() );
	}
	return names;
}

} // namespace idhan::http
