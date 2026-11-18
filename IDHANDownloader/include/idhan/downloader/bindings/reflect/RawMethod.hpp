#pragma once

#include <meta>
#include <string_view>

namespace idhan::js
{

struct RawMethod
{
	const char* m_name;
	int m_argument_count;

	consteval RawMethod( std::string_view name, int argument_count ) :
	  m_name( std::define_static_string( name ) ),
	  m_argument_count( argument_count )
	{}
};

} // namespace idhan::js
