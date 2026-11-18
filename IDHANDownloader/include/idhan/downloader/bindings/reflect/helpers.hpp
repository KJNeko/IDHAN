#pragma once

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

} // namespace idhan::js