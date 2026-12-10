#pragma once

#include <format>
#include <string>
#include <string_view>

namespace idhan::httpapi
{

inline std::string jsonString( const std::string_view text )
{
	std::string result { '"' };
	for ( const char character : text )
	{
		const auto byte { static_cast< unsigned char >( character ) };
		if ( character == '"' || character == '\\' )
		{
			result += '\\';
			result += character;
		}
		else if ( byte < 0x20 )
			result += std::format( "\\u{:04x}", byte );
		else
			result += character;
	}
	result += '"';
	return result;
}

} // namespace idhan::httpapi
