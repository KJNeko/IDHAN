#pragma once
#include <cstddef>
#include <meta>
#include <string_view>

namespace idhan::js
{

struct Method
{
	const char* m_name;
	std::size_t length;

	consteval explicit Method( std::string_view text ) :
	  m_name( std::define_static_string( text ) ),
	  length( text.size() )
	{}
};

} // namespace idhan::js
