#pragma once
#include <cstddef>
#include <exception>
#include <expected>
#include <meta>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "quickjs.h"

namespace idhan::js
{

using ConvertError = std::string;

template < typename T >
consteval std::string_view missingConverterMessage()
{
	std::string message { "No c++ converter converter registered for " };
	message += std::meta::display_string_of( ^^T );

	return std::string_view { std::define_static_string( message ) };
}

template < typename T >
std::expected< T, ConvertError > convertTo( JSContext* ctx, JSValueConst value )
{
	static_assert( false, missingConverterMessage< T >() );
}

template <>
inline std::expected< std::string, ConvertError > convertTo( JSContext* ctx, JSValueConst value )
{
	std::size_t length {};
	const char* text { JS_ToCStringLen( ctx, &length, value ) };

	if ( text == nullptr )
	{
		return std::unexpected { "Failed to convert string." };
	}

	try
	{
		std::string result { text, length };

		JS_FreeCString( ctx, text );

		return result;
	}
	catch ( ... )
	{
		JS_FreeCString( ctx, text );
		std::rethrow_exception( std::current_exception() );
	}
}

template <>
inline std::expected< std::optional< std::string >, ConvertError > convertTo( JSContext* ctx, JSValueConst value )
{
	if ( JS_IsUndefined( value ) )
	{
		return std::optional< std::string > {};
	}

	auto converted_e { convertTo< std::string >( ctx, value ) };

	if ( !converted_e.has_value() )
	{
		return std::unexpected( std::move( converted_e.error() ) );
	}

	return std::optional< std::string > { std::move( converted_e.value() ) };
}

} // namespace idhan::js
