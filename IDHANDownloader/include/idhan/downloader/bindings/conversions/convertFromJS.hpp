#pragma once
#include <concepts>
#include <cstddef>
#include <exception>
#include <expected>
#include <meta>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/downloader/bindings/reflect/traits.hpp"
#include "idhan/downloader/handles/JSFunc.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
consteval std::string_view missingConverterMessage()
{
	std::string message { "No c++ converter converter registered for " };
	message += std::meta::display_string_of( ^^T );

	return std::string_view { std::define_static_string( message ) };
}

template < typename T >
std::expected< T, JSException > convertFromJS( JSContext* ctx, JSValueConst value )
{
	using CleanT = std::remove_cvref_t< T >;

	if constexpr ( std::is_integral_v< CleanT > )
	{
		if ( !JS_IsNumber( value ) )
		{
			JS_ThrowTypeError( ctx, "Expected number." );
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };
		}

		std::int64_t number { 0 };

		if ( JS_ToInt64( ctx, &number, value ) < 0 )
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };

		return static_cast< T >( number );
	}
	else if constexpr ( std::same_as< CleanT, JSFunc > )
	{
		return JSFunc::fromValue( JSValueHandle { ctx, JS_DupValue( ctx, value ) } );
	}
	else if constexpr ( std::same_as< CleanT, JSValueHandle > )
	{
		return JSValueHandle { ctx, JS_DupValue( ctx, value ) };
	}
	else if constexpr ( std::same_as< CleanT, std::optional< JSValueHandle > > )
	{
		if ( JS_IsUndefined( value ) ) return std::nullopt;

		return std::optional< JSValueHandle > { std::in_place, ctx, JS_DupValue( ctx, value ) };
	}
	else if constexpr ( isSharedPtrType( ^^CleanT ) )
	{
		using Object = typename CleanT::element_type;
		static_assert(
			!std::is_const_v< Object >, "Bound objects must be held as std::shared_ptr< T >, not a const T" );
		static_assert( bindingClassProblem( ^^Object ).empty(), bindingClassProblem( ^^Object ) );

		if ( JS_IsNull( value ) ) return CleanT {};

		auto* handle { bindingHandle< Object >( ctx, value ) };

		if ( handle == nullptr )
			return std::unexpected { JSException::take( IDHANJSRuntime::fromContext( ctx )->sharedContext() ) };

		return CleanT { handle->m_instance };
	}
	else
	{
		static_assert( false, missingConverterMessage< T >() );
	}
}

template <>
inline std::expected< std::string, JSException > convertFromJS( JSContext* ctx, JSValueConst value )
{
	return JSValueHandle { ctx, JS_DupValue( ctx, value ) }.toString();
}

template <>
inline std::expected< std::optional< std::string >, JSException > convertFromJS( JSContext* ctx, JSValueConst value )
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

	return std::optional< std::string > { std::move( *converted_e ) };
}

} // namespace idhan::js
