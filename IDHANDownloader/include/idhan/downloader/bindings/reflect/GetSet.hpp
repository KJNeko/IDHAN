#pragma once
#include <meta>
#include <string_view>

namespace idhan::js
{

struct Getter
{
	const char* m_name;

	consteval explicit Getter( std::string_view text ) : m_name( std::define_static_string( text ) ) {}
};

struct Setter
{
	const char* m_name;

	consteval explicit Setter( std::string_view text ) : m_name( std::define_static_string( text ) ) {}
};

} // namespace idhan::js
