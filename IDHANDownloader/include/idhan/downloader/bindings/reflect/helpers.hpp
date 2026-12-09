#pragma once

#include <meta>

namespace idhan::js
{

consteval auto getPublicMembers( const std::meta::info info )
{
	return std::define_static_array( std::meta::members_of( info, std::meta::access_context::current() ) );
}

template < typename Annotation >
consteval auto annotationsOf( const std::meta::info info )
{
	return std::define_static_array( std::meta::annotations_of_with_type( info, ^^Annotation ) );
}

template < typename Annotation >
consteval bool hasAnnotation( const std::meta::info info )
{
	return !std::meta::annotations_of_with_type( info, ^^Annotation ).empty();
}

consteval bool isSpecializationOf( const std::meta::info type, const std::meta::info templ )
{
	const auto clean { std::meta::dealias( std::meta::remove_cvref( type ) ) };

	if ( !std::meta::has_template_arguments( clean ) ) return false;

	return std::meta::template_of( clean ) == templ;
}

} // namespace idhan::js
