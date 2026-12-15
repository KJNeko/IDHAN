#pragma once

#include <expected>
#include <memory>
#include <meta>
#include <utility>

#include "BindingHandle.hpp"
#include "PromiseResult.hpp"
#include "arguments.hpp"
#include "callback.hpp"
#include "helpers.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"
#include "idhan/downloader/handles/JSObject.hpp"
#include "quickjs.h"
#include "traits.hpp"

namespace idhan::js
{

consteval bool isInstanceMethod( const std::meta::info member )
{
	return std::meta::is_class_member( member ) && !std::meta::is_static_member( member );
}

template < std::meta::info member, typename T, typename... Arguments >
auto callNative( const std::shared_ptr< T >& instance, Arguments&&... arguments )
{
	if constexpr ( isInstanceMethod( member ) )
	{
		return instance.get()->[:member:]( std::forward< Arguments >( arguments )... );
	}
	else
	{
		return [:member:]( std::forward< Arguments >( arguments )... );
	}
}

template < std::meta::info member, typename T, typename... Arguments >
JSValue callNativeToJS( JSContext* ctx, const std::shared_ptr< T >& instance, Arguments&&... arguments )
{
	constexpr auto return_type { std::meta::return_type_of( member ) };

	if constexpr ( return_type == ^^void )
	{
		callNative< member >( instance, std::forward< Arguments >( arguments )... );
		return JS_UNDEFINED;
	}
	else if constexpr ( isCoroutineType( return_type ) )
	{
		static_assert(
			!hasReferenceParameter( member ),
			"Bound coroutines must take parameters by value; references would dangle once the call returns" );

		auto ret { callNative< member >( instance, std::forward< Arguments >( arguments )... ) };

		return startPromise( ctx, std::move( ret ), std::shared_ptr< const void > { instance } );
	}
	else
	{
		return convertFromNative( ctx, callNative< member >( instance, std::forward< Arguments >( arguments )... ) );
	}
}

template < typename T, std::meta::info member >
std::expected< JSValue, JSException > invokeMethodArguments(
	JSContext* ctx,
	JSValueConst this_value,
	int argument_count,
	JSValueConst* arguments,
	const std::shared_ptr< T >& instance )
{
	auto count_e { checkArgumentCount< member, methodReceiverParameterCount( member ) >( ctx, argument_count ) };
	if ( !count_e ) return std::unexpected { std::move( count_e.error() ) };

	using Result = std::expected< JSValue, JSException >;

	const auto call {
		[ ctx, &instance ]< typename... Arguments >( Arguments&&... converted )
		{ return callNativeToJS< member >( ctx, instance, std::forward< Arguments >( converted )... ); }
	};

	if constexpr ( methodReceiverParameterCount( member ) == 0 )
	{
		return callWithJSArguments< Result, member, 0 >( ctx, argument_count, arguments, call );
	}
	else
	{
		auto receiver_e { JSObject::fromValue( JSValueHandle::duplicateOf( ctx, this_value ) ) };
		if ( !receiver_e ) return std::unexpected { std::move( receiver_e.error() ) };

		return callWithJSArguments< Result, member, 1 >( ctx, argument_count, arguments, call, *receiver_e );
	}
}

template < typename T, std::meta::info member >
JSValue invokeMethodWithInstance(
	JSContext* ctx,
	JSValueConst this_value,
	int argument_count,
	JSValueConst* arguments,
	const std::shared_ptr< T >& instance )
{
	auto result_e { invokeMethodArguments< T, member >( ctx, this_value, argument_count, arguments, instance ) };
	const JSValue result { result_e ? *result_e : std::move( result_e.error() ).raise( ctx ) };

	if constexpr ( hasAnnotation< PromiseResult >( member ) ) return promiseBindingResult( ctx, result );

	return result;
}

template < typename T, std::meta::info member >
JSValue invokeMethodUnchecked( JSContext* ctx, JSValueConst this_value, int argument_count, JSValueConst* arguments )
{
	if constexpr ( isInstanceMethod( member ) )
	{
		auto* handle { bindingHandle< T >( ctx, this_value ) };
		if ( handle == nullptr ) return JS_EXCEPTION;

		return invokeMethodWithInstance< T, member >( ctx, this_value, argument_count, arguments, handle->m_instance );
	}
	else
	{
		return invokeMethodWithInstance< T, member >(
			ctx, this_value, argument_count, arguments, std::shared_ptr< T > {} );
	}
}

template < typename T, std::meta::info member >
JSValue invokeMethod( JSContext* ctx, JSValueConst this_value, int argument_count, JSValueConst* arguments )
{
	return checkedBindingCallback< invokeMethodUnchecked< T, member > >( ctx, this_value, argument_count, arguments );
}

} // namespace idhan::js
