#pragma once

#include <cstddef>
#include <memory>
#include <meta>
#include <type_traits>
#include <utility>

#include "BindingHandle.hpp"
#include "PromiseResult.hpp"
#include "alloc.hpp"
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

template < std::meta::info member, typename T, typename... Arguments >
auto callNative( T* instance, Arguments&&... arguments )
{
	if constexpr ( !std::meta::is_class_member( member ) || std::meta::is_static_member( member ) )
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
	const std::shared_ptr< T >& instance,
	int argument_count,
	JSValueConst* arguments,
	Converted&&... converted )
{
	constexpr auto return_type { returnTypeOf( member ) };
	constexpr auto parameters { std::define_static_array( std::meta::parameters_of( member ) ) };
	constexpr auto receiver_count { methodReceiverParameterCount( member ) };

	if constexpr ( ParamIndex == parameters.size() )
	{
		if constexpr ( return_type == ^^void )
		{
			callNative< member >( instance.get(), std::forward< Converted >( converted )... );
			return JS_UNDEFINED;
		}
		else if constexpr ( isCoroutineType( return_type ) )
		{
			static_assert(
				!hasReferenceParameter( member ),
				"Bound coroutines must take parameters by value; references would dangle once the call returns" );

			auto ret { callNative< member >( instance.get(), std::forward< Converted >( converted )... ) };

			return startPromise( ctx, std::move( ret ), std::shared_ptr< const void > { instance } );
		}
		else
		{
			auto ret { callNative< member >( instance.get(), std::forward< Converted >( converted )... ) };

			return convertFromNative( ctx, std::move( ret ) );
		}
	}
	else
	{
		// Grab argument type
		using Argument = std::remove_cvref_t< typename[:std::meta::type_of( parameters[ ParamIndex ] ):] >;

		// Missing optional arguments are converted from undefined.
		constexpr auto argument_index { ParamIndex - receiver_count };
		const JSValueConst value {
			argument_index < static_cast< std::size_t >( argument_count ) ? arguments[ argument_index ] : JS_UNDEFINED
		};

		auto argument_e { convertFromJS< Argument >( ctx, value ) };

		if ( !argument_e.has_value() ) return std::move( argument_e.error() ).raise( ctx );

		return invokeMethodConverted< T, member, ParamIndex + 1 >(
			ctx,
			instance,
			argument_count,
			arguments,
			std::forward< Converted >( converted )...,
			std::move( *argument_e ) );
	}
}

template < typename T, std::meta::info member >
JSValue invokeMethodArguments(
	JSContext* ctx,
	JSValueConst this_value,
	int argument_count,
	JSValueConst* arguments,
	const std::shared_ptr< T >& instance )
{
	if constexpr ( methodReceiverParameterCount( member ) != 0 )
	{
		auto receiver_e { JSObject::fromValue( JSValueHandle::duplicateOf( ctx, this_value ) ) };

		if ( !receiver_e ) return std::move( receiver_e.error() ).raise( ctx );

		return invokeMethodConverted< T, member, 1 >( ctx, instance, argument_count, arguments, *receiver_e );
	}
	else
	{
		return invokeMethodConverted< T, member >( ctx, instance, argument_count, arguments );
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
	constexpr auto required_count { requiredArgumentCount( member ) - methodReceiverParameterCount( member ) };
	if ( argument_count < static_cast< int >( required_count ) )
		return JS_ThrowTypeError(
			ctx, "Expected at least %d args, got %d", static_cast< int >( required_count ), argument_count );

	auto result { invokeMethodArguments< T, member >( ctx, this_value, argument_count, arguments, instance ) };
	if constexpr ( !std::meta::annotations_of_with_type( member, ^^PromiseResult ).empty() )
		return promiseBindingResult( ctx, result );

	return result;
}

template < typename T, std::meta::info member >
JSValue invokeMethodUnchecked( JSContext* ctx, JSValueConst this_value, int argument_count, JSValueConst* arguments )
{
	if constexpr ( std::meta::is_class_member( member ) && !std::meta::is_static_member( member ) )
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
