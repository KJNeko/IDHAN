#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>

namespace idhan::http
{

constexpr std::string openAPIQuote( std::string_view value )
{
	std::string text;
	text.reserve( value.size() + 2 );
	text += '"';
	constexpr std::string_view hex { "0123456789abcdef" };
	std::size_t start {};
	const auto* data { value.data() };
	for ( std::size_t index {}; index < value.size(); ++index )
	{
		const auto character { static_cast< unsigned char >( data[ index ] ) };
		if ( character >= 0x20 && character != '"' && character != '\\' ) continue;

		text.append( data + start, index - start );
		if ( character == '"' || character == '\\' )
		{
			text += '\\';
			text += static_cast< char >( character );
		}
		else
		{
			text += "\\u00";
			text += hex[ character >> 4 ];
			text += hex[ character & 15 ];
		}
		start = index + 1;
	}
	if ( start < value.size() ) text.append( data + start, value.size() - start );

	text += '"';
	return text;
}

template < std::integral T >
constexpr std::string openAPINumber( T value )
{
	using Unsigned = std::make_unsigned_t< T >;
	Unsigned magnitude { static_cast< Unsigned >( value ) };
	bool negative {};
	if constexpr ( std::signed_integral< T > )
	{
		negative = value < 0;
		if ( negative ) magnitude = static_cast< Unsigned >( Unsigned {} - magnitude );
	}
	std::string text;
	do
	{
		text += static_cast< char >( '0' + magnitude % 10 );
		magnitude /= 10;
	}
	while ( magnitude );
	if ( negative ) text += '-';

	std::ranges::reverse( text );
	return text;
}

} // namespace idhan::http
