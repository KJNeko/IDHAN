#pragma once

#include <meta>
#include <string_view>

namespace idhan::js
{

struct globalMethod
{
	const char* m_name;

	consteval explicit globalMethod( std::string_view name ) : m_name( std::define_static_string( name ) ) {}
};

} // namespace idhan::js
