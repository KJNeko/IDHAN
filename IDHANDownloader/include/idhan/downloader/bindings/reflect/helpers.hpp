#pragma once

#include <algorithm>
#include <cstddef>
#include <meta>
#include <optional>
#include <vector>

#include "Constructor.hpp"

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

consteval auto getConstructorBindings( const std::meta::info type )
{
	std::vector< std::meta::info > constructors;

	for ( const auto member : getPublicMembers( type ) )
	{
		if ( !std::meta::is_constructor( member ) ) continue;

		if ( std::meta::is_copy_constructor( member ) ) continue;

		if ( std::meta::is_move_constructor( member ) ) continue;

		if ( !hasAnnotation< Constructor >( member ) ) continue;

		constructors.push_back( member );
	}

	return std::define_static_array( constructors );
}

consteval std::size_t maximumArgumentCount( const std::meta::info type )
{
	std::size_t count {};

	for ( const auto constructor : getConstructorBindings( type ) )
		count = std::max( count, std::meta::parameters_of( constructor ).size() );

	return count;
}

// Trailing std::optional parameters may be omitted by JavaScript callers.
consteval std::size_t requiredArgumentCount( const std::meta::info member )
{
	const auto parameters { std::meta::parameters_of( member ) };
	auto count { parameters.size() };

	while ( count > 0 && isSpecializationOf( std::meta::type_of( parameters[ count - 1 ] ), ^^std::optional ) ) --count;

	return count;
}

// An overloaded JavaScript constructor reports its minimum required arity.
consteval std::size_t constructorLength( const std::meta::info type )
{
	const auto constructors { getConstructorBindings( type ) };

	if ( constructors.empty() ) return 0;

	auto count { requiredArgumentCount( constructors[ 0 ] ) };

	for ( const auto constructor : constructors ) count = std::min( count, requiredArgumentCount( constructor ) );

	return count;
}

} // namespace idhan::js
