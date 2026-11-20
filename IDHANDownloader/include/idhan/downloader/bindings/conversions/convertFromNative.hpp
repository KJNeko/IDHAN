#pragma once
#include <folly/coro/Task.h>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <meta>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "convertFromJS.hpp"
#include "fgl/defines.hpp"
#include "idhan/downloader/handles/JSReturn.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"
#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/downloader/bindings/reflect/traits.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
JSValue convertFromNative( JSContext* ctx, T&& value );

template < typename T >
JSValue convertArrayFromNative( JSContext* ctx, T&& values )
{
	JSReturn array { ctx, JS_NewArray( ctx ) };

	if ( array.isException() ) return array.release();

	std::uint32_t index {};

	for ( auto&& element : values )
	{
		JSValue converted { convertFromNative( ctx, std::forward_like< T >( element ) ) };

		if ( JS_IsException( converted ) ) return converted;

		if ( JS_SetPropertyUint32( ctx, array.m_value, index++, converted ) < 0 ) return JS_EXCEPTION;
	}

	return array.release();
}

//! Dispatches on the cleaned type, so lvalues, rvalues and const values share one conversion.
template < typename T >
JSValue convertFromNative( JSContext* ctx, T&& value )
{
	using CleanT = std::remove_cvref_t< T >;

	if constexpr ( isSpecializationOf( ^^CleanT, ^^std::optional ) )
	{
		if ( !value ) return JS_NULL;

		return convertFromNative( ctx, *std::forward< T >( value ) );
	}
	else if constexpr ( isSharedPtrType( ^^CleanT ) )
	{
		using Object = typename CleanT::element_type;
		static_assert( bindingClassProblem( ^^Object ).empty(), bindingClassProblem( ^^Object ) );

		if ( !value ) return JS_NULL;

		return wrapNativeObject< Object >( ctx, std::shared_ptr< Object > { std::forward< T >( value ) } );
	}
	else if constexpr ( isSpecializationOf( ^^CleanT, ^^std::vector ) )
	{
		return convertArrayFromNative( ctx, std::forward< T >( value ) );
	}
	else if constexpr ( isCoroutineType( ^^CleanT ) )
	{
		return startPromise( ctx, std::forward< T >( value ), {} );
	}
	else if constexpr ( std::same_as< CleanT, bool > )
	{
		return JS_NewBool( ctx, value );
	}
	else if constexpr ( std::floating_point< CleanT > )
	{
		return JS_NewFloat64( ctx, static_cast< double >( value ) );
	}
	else if constexpr ( std::same_as< CleanT, std::uint64_t > )
	{
		// Bigint specific
		return JS_NewBigUint64( ctx, value );
	}
	else if constexpr ( std::is_integral_v< CleanT > )
	{
		return JS_NewInt64( ctx, static_cast< std::int64_t >( value ) );
	}
	else if constexpr ( std::same_as< CleanT, std::string > || std::same_as< CleanT, std::string_view > )
	{
		return JS_NewStringLen( ctx, value.data(), value.size() );
	}
	else if constexpr ( isBindingClass( ^^CleanT ) )
	{
		return wrapNativeObject< CleanT >( ctx, std::make_shared< CleanT >( std::forward< T >( value ) ) );
	}
	else
	{
		static_assert( false, missingConverterMessage< CleanT >() );
	}

	FGL_UNREACHABLE();
}

} // namespace idhan::js
