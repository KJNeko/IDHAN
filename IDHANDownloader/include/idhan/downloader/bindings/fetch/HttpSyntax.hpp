#pragma once

#include <folly/Range.h>

#include <algorithm>
#include <string_view>

namespace idhan::network
{

inline constexpr std::string_view http_whitespace { " \t\r\n" };

inline bool isHeaderToken( const std::string_view text )
{
	constexpr std::string_view token_characters {
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'*+-.^`_|~"
	};
	return !text.empty() && text.find_first_not_of( token_characters ) == std::string_view::npos;
}

inline bool isControlCharacter( const unsigned char character )
{
	return character < 32 || character == 127;
}

inline bool isCookieValue( const std::string_view text )
{
	return std::ranges::none_of(
		text, []( const unsigned char character ) { return isControlCharacter( character ) || character == ';'; } );
}

inline bool isUserAgent( const std::string_view text )
{
	return !text.empty() && std::ranges::none_of( text, isControlCharacter );
}

inline bool isCookiePath( const std::string_view text )
{
	return text.starts_with( '/' ) && std::ranges::none_of( text, isControlCharacter );
}

inline bool equalsIgnoreCase( const std::string_view left, const std::string_view right )
{
	return std::ranges::equal( left, right, folly::AsciiCaseInsensitive {} );
}

inline std::string_view trimHttpWhitespace( const std::string_view text )
{
	const auto first { text.find_first_not_of( http_whitespace ) };
	if ( first == std::string_view::npos ) return {};

	return text.substr( first, text.find_last_not_of( http_whitespace ) - first + 1 );
}

} // namespace idhan::network
