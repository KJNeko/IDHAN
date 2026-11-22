#pragma once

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

consteval auto getConstructorBindings( const std::meta::info type )
{
	std::vector< std::meta::info > constructors;

	for ( const auto member : getPublicMembers( type ) )
	{
		if ( !std::meta::is_constructor( member ) ) continue;

		if ( std::meta::is_copy_constructor( member ) ) continue;

		if ( std::meta::is_move_constructor( member ) ) continue;

		if ( std::meta::annotations_of_with_type( member, ^^Constructor ).empty() ) continue;

		constructors.push_back( member );
	}

	return std::define_static_array( constructors );
}

consteval std::size_t maximumArgumentCount( const std::meta::info type )
{
	std::size_t count {};

	for ( const auto constructor : getConstructorBindings( type ) )
	{
		const auto size { std::meta::parameters_of( constructor ).size() };

		if ( size > count ) count = size;
	}

	return count;
}

consteval std::meta::info returnTypeOf( const std::meta::info info )
{
	auto return_type { std::meta::return_type_of( info ) };

	return return_type;
}

consteval bool isOptionalReturnType( const std::meta::info info )
{
	return std::meta::has_template_arguments( info ) && std::meta::template_of( info ) == ^^std::optional;
}

// Trailing std::optional parameters may be omitted by JavaScript callers.
consteval std::size_t requiredArgumentCount( const std::meta::info member )
{
	const auto parameters { std::meta::parameters_of( member ) };
	auto count { parameters.size() };

	while ( count > 0 )
	{
		const auto type { std::meta::remove_cvref( std::meta::type_of( parameters[ count - 1 ] ) ) };

		if ( !isOptionalReturnType( type ) ) break;

		--count;
	}

	return count;
}

// An overloaded JavaScript constructor reports its minimum required arity.
template < typename T >
consteval std::size_t constructorLength()
{
	const auto constructors { getConstructorBindings( ^^T ) };

	if ( constructors.empty() ) return 0;

	auto count { requiredArgumentCount( constructors[ 0 ] ) };

	for ( const auto constructor : constructors )
	{
		const auto required { requiredArgumentCount( constructor ) };

		if ( required < count ) count = required;
	}

	return count;
}

} // namespace idhan::js
