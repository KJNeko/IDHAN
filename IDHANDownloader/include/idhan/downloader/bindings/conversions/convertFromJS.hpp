#pragma once
#include <cstddef>
#include <exception>
#include <expected>
#include <meta>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/downloader/bindings/reflect/traits.hpp"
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

//! On failure, a JavaScript exception is pending on ctx; callers return JS_EXCEPTION.
template < typename T >
std::expected< T, ConvertError > convertFromJS( JSContext* ctx, JSValueConst value )
{
	using CleanT = std::remove_cvref_t< T >;

	if constexpr ( std::is_integral_v< CleanT > )
	{
		if ( !JS_IsNumber( value ) )
		{
			JS_ThrowTypeError( ctx, "Expected number." );
			return std::unexpected { "Expected number." };
		}

		std::int64_t number { 0 };

		if ( JS_ToInt64( ctx, &number, value ) < 0 ) return std::unexpected( "Failed to convert number." );

		return static_cast< T >( number );
	}
	else if constexpr ( isSharedPtrType( ^^CleanT ) )
	{
		using Object = typename CleanT::element_type;
		static_assert(
			!std::is_const_v< Object >, "Bound objects must be held as std::shared_ptr< T >, not a const T" );
		static_assert( bindingClassProblem( ^^Object ).empty(), bindingClassProblem( ^^Object ) );

		if ( JS_IsNull( value ) ) return CleanT {};

		auto* handle { bindingHandle< Object >( ctx, value ) };

		if ( handle == nullptr ) return std::unexpected { "Expected a bound object." };

		return CleanT { handle->m_instance };
	}
	else
	{
		static_assert( false, missingConverterMessage< T >() );
	}
}

template <>
inline std::expected< std::string, ConvertError > convertFromJS( JSContext* ctx, JSValueConst value )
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
inline std::expected< std::optional< std::string >, ConvertError > convertFromJS( JSContext* ctx, JSValueConst value )
{
	if ( JS_IsUndefined( value ) )
	{
		return std::optional< std::string > {};
	}

	auto converted_e { convertFromJS< std::string >( ctx, value ) };

	if ( !converted_e.has_value() )
	{
		return std::unexpected( std::move( converted_e.error() ) );
	}

	return std::optional< std::string > { std::move( converted_e.value() ) };
}

} // namespace idhan::js
