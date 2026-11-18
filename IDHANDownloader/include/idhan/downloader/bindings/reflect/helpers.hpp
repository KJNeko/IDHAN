#pragma once

#include <cstddef>
#include <meta>
#include <optional>

namespace idhan::js
{

consteval auto getPublicMembers( const std::meta::info info )
{
	return std::define_static_array( std::meta::members_of( info, std::meta::access_context::current() ) );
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

} // namespace idhan::js
