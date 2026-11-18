#pragma once

#include <cstddef>
#include <meta>
#include <type_traits>
#include <utility>

#include "alloc.hpp"
#include "callback.hpp"
#include "helpers.hpp"
#include "idhan/downloader/bindings/conversions/convertFrom.hpp"
#include "idhan/downloader/bindings/conversions/convertTo.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < std::meta::info member, typename T, typename... Arguments >
auto callNative( T* instance, Arguments&&... arguments )
{
	if constexpr ( std::meta::is_static_member( member ) )
	{
		return [:member:]( std::forward< Arguments >( arguments )... );
	}
	else
	{
		return instance->[:member:]( std::forward< Arguments >( arguments )... );
	}
}

template < typename T, std::meta::info member, std::size_t ParamIndex = 0, typename... Converted >
JSValue invokeMethodConverted(
	JSContext* ctx,
	T* instance,
	int argument_count,
	JSValueConst* arguments,
	Converted&&... converted )
{
	constexpr auto return_type { returnTypeOf( member ) };
	constexpr auto parameters { std::define_static_array( std::meta::parameters_of( member ) ) };
	constexpr auto required_count { requiredArgumentCount( member ) };

	if ( argument_count < static_cast< int >( required_count ) )
		return JS_ThrowTypeError(
			ctx, "Expected at least %d args, got %d", static_cast< int >( required_count ), argument_count );

	if constexpr ( ParamIndex == parameters.size() )
	{
		if constexpr ( return_type == ^^void )
		{
			callNative< member >( instance, std::forward< Converted >( converted )... );
			return JS_UNDEFINED;
		}
		else
		{
			auto ret { callNative< member >( instance, std::forward< Converted >( converted )... ) };

			if constexpr ( isOptionalReturnType( return_type ) )
				return convertOptional( ctx, std::move( ret ) );
			else
				return convertFrom< typename[:return_type:] >( ctx, std::move( ret ) );
		}
	}
	else
	{
		// Grab argument type
		using Argument = std::remove_cvref_t< typename[:std::meta::type_of( parameters[ ParamIndex ] ):] >;

		// Missing optional arguments are converted from undefined.
		const JSValueConst value { ParamIndex < argument_count ? arguments[ ParamIndex ] : JS_UNDEFINED };

		auto argument_e { convertTo< Argument >( ctx, value ) };

		if ( !argument_e ) return JS_EXCEPTION;

		return invokeMethodConverted< T, member, ParamIndex + 1 >(
			ctx,
			instance,
			argument_count,
			arguments,
			std::forward< Converted >( converted )...,
			std::move( argument_e.value() ) );
	}
}

template < typename T, std::meta::info member >
JSValue invokeMethodUnchecked( JSContext* ctx, JSValueConst this_value, int argument_count, JSValueConst* arguments )
{
	T* instance { nullptr };

	if constexpr ( !std::meta::is_static_member( member ) )
	{
		instance = static_cast< T* >( JS_GetOpaque2( ctx, this_value, BindingClassID< T >::class_id ) );

		if ( instance == nullptr ) return JS_EXCEPTION;
	}

	return invokeMethodConverted< T, member >( ctx, instance, argument_count, arguments );
}

template < typename T, std::meta::info member >
JSValue invokeMethod( JSContext* ctx, JSValueConst this_value, int argument_count, JSValueConst* arguments )
{
	return checkedBindingCallback< invokeMethodUnchecked< T, member > >( ctx, this_value, argument_count, arguments );
}

} // namespace idhan::js
