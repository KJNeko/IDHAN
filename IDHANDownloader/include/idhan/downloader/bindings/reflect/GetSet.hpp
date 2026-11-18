#pragma once
#include <meta>
#include <string_view>

namespace idhan::js
{

struct Getter
{
	const char* m_name;
	std::size_t m_length;

	consteval explicit Getter( std::string_view text ) :
	  m_name( std::define_static_string( text ) ),
	  m_length( text.size() )
	{}
};

struct Setter
{
	const char* m_name;
	std::size_t m_length;

	consteval explicit Setter( std::string_view text ) :
	  m_name( std::define_static_string( text ) ),
	  m_length( text.size() )
	{}
};

} // namespace idhan::js
