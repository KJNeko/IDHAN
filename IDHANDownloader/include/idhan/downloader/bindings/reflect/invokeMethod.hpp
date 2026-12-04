#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <meta>
#include <type_traits>
#include <utility>

#include "BindingHandle.hpp"
#include "PromiseResult.hpp"
#include "alloc.hpp"
#include "arguments.hpp"
#include "callback.hpp"
#include "helpers.hpp"
#include "idhan/downloader/bindings/conversions/convertFromJS.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "idhan/downloader/handles/JSObject.hpp"
#include "quickjs.h"
#include "traits.hpp"

namespace idhan::js
{

consteval std::size_t methodReceiverParameterCount( std::meta::info member )
{
	if ( !std::meta::is_class_member( member ) ) return 0;

	const auto parameters { std::meta::parameters_of( member ) };

	if ( parameters.empty() ) return 0;

	using Receiver = const JSObject&;
	return std::meta::dealias( std::meta::type_of( parameters.front() ) ) == std::meta::dealias( ^^Receiver ) ? 1 : 0;
}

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
	auto count_e { checkArgumentCount< member, methodReceiverParameterCount( member ) >( ctx, argument_count ) };
	if ( !count_e ) return std::move( count_e.error() ).raise( ctx );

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

template < std::meta::info member >
consteval void checkDataMemberBinding()
{
	static_assert(
		std::meta::is_nonstatic_data_member( member ), "Function should only be used for nonstatic data members" );
	static_assert(
		isSharedPtrType( std::meta::type_of( member ) ) || !isBindingClass( std::meta::type_of( member ) ),
		"Bound object data members must be held as std::shared_ptr< T >" );
}

template < typename T, std::meta::info member >
JSValueHandle getCachedMember( JSContext* ctx, BindingHandle< T >& handle )
{
	constexpr auto index { cachedMemberIndex( ^^T, member ) };
	static_assert( index < cachedMembers( ^^T ).size(), "Member is not a cached object member" );
	using Object = typename std::remove_cvref_t< typename[:std::meta::type_of( member ):] >::element_type;

	JSMemberValue& cached { handle.m_cached[ index ] };
	const auto& native { handle.m_instance.get()->[:member:] };

	if ( !native )
	{
		cached = JSMemberValue {};
		return JSValueHandle { ctx, JS_NULL };
	}

	const auto* cached_handle { bindingHandle< Object >( cached.get() ) };
	const bool is_current { cached_handle != nullptr && cached_handle->m_instance == native };

	if ( is_current ) return cached.duplicate( ctx );

	JSValueHandle object { ctx, wrapNativeObject< Object >( ctx, native ) };

	if ( object.isException() ) return std::move( object );

	cached = JSMemberValue { object };

	return std::move( object );
}

template < typename T, std::meta::info member >
JSValueHandle setCachedMember( JSContext* ctx, BindingHandle< T >& handle, const JSValueHandle& value )
{
	constexpr auto index { cachedMemberIndex( ^^T, member ) };
	static_assert( index < cachedMembers( ^^T ).size(), "Member is not a cached object member" );
	using Member = std::remove_cvref_t< typename[:std::meta::type_of( member ):] >;

	auto native_e { convertFromJS< Member >( ctx, value.get() ) };

	if ( !native_e.has_value() ) return JSValueHandle { ctx, std::move( native_e.error() ).raise( ctx ) };

	handle.m_instance.get()->[:member:] = std::move( *native_e );

	handle.m_cached[ index ] = value.isNull() ? JSMemberValue {} : JSMemberValue { value };

	return JSValueHandle { ctx, JS_UNDEFINED };
}

template < typename T, std::meta::info member >
JSValue invokeGenericGetMemberUnchecked( JSContext* ctx, JSValueConst this_value, int, JSValueConst* )
{
	checkDataMemberBinding< member >();

	auto* handle { bindingHandle< T >( ctx, this_value ) };

	if ( handle == nullptr ) return JS_EXCEPTION;

	if constexpr ( isCachedMember( member ) )
	{
		return getCachedMember< T, member >( ctx, *handle ).release();
	}
	else
	{
		return convertFromNative( ctx, handle->m_instance.get()->[:member:] );
	}
}

template < typename T, std::meta::info member >
JSValue invokeGenericSetMemberUnchecked( JSContext* ctx, JSValueConst this_value, int argc, JSValueConst* argv )
{
	checkDataMemberBinding< member >();
	static_assert( !std::is_const_v< typename[:std::meta::type_of( member ):] >, "Setter on a const data member" );

	auto* handle { bindingHandle< T >( ctx, this_value ) };

	if ( handle == nullptr ) return JS_EXCEPTION;

	if ( argc < 1 ) return JS_ThrowTypeError( ctx, "Expected 1 argument, got %d", argc );

	if constexpr ( isCachedMember( member ) )
	{
		auto value { JSValueHandle::duplicateOf( ctx, argv[ 0 ] ) };
		return setCachedMember< T, member >( ctx, *handle, value ).release();
	}
	else
	{
		using Member = std::remove_cvref_t< typename[:std::meta::type_of( member ):] >;
		auto value_e { convertFromJS< Member >( ctx, argv[ 0 ] ) };

		if ( !value_e.has_value() ) return std::move( value_e.error() ).raise( ctx );

		handle->m_instance.get()->[:member:] = std::move( *value_e );

		return JS_UNDEFINED;
	}
}

template < typename T, std::meta::info member >
JSValue invokeGenericGetMember( JSContext* ctx, JSValueConst this_value, int argc, JSValueConst* argv )
{
	return checkedBindingCallback< invokeGenericGetMemberUnchecked< T, member > >( ctx, this_value, argc, argv );
}

template < typename T, std::meta::info member >
JSValue invokeGenericSetMember( JSContext* ctx, JSValueConst this_value, int argc, JSValueConst* argv )
{
	return checkedBindingCallback< invokeGenericSetMemberUnchecked< T, member > >( ctx, this_value, argc, argv );
}

} // namespace idhan::js
