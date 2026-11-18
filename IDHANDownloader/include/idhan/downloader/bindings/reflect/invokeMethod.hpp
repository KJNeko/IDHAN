#pragma once

#include <cstddef>
#include <meta>
#include <type_traits>
#include <utility>

#include "BindingHandle.hpp"
#include "alloc.hpp"
#include "callback.hpp"
#include "helpers.hpp"
#include "idhan/downloader/bindings/conversions/convertFromJS.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "quickjs.h"
#include "traits.hpp"

namespace idhan::js
{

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

			return convertFromNative( ctx, std::move( ret ) );
		}
	}
	else
	{
		// Grab argument type
		using Argument = std::remove_cvref_t< typename[:std::meta::type_of( parameters[ ParamIndex ] ):] >;

		// Missing optional arguments are converted from undefined.
		const JSValueConst value { ParamIndex < argument_count ? arguments[ ParamIndex ] : JS_UNDEFINED };

		auto argument_e { convertFromJS< Argument >( ctx, value ) };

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

	if constexpr ( std::meta::is_class_member( member ) && !std::meta::is_static_member( member ) )
	{
		instance = bindingInstance< T >( ctx, this_value );

		if ( instance == nullptr ) return JS_EXCEPTION;
	}

	return invokeMethodConverted< T, member >( ctx, instance, argument_count, arguments );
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
JSValue getCachedMember( JSContext* ctx, BindingHandle< T >& handle )
{
	constexpr auto index { cachedMemberIndex( ^^T, member ) };
	static_assert( index < cachedMembers( ^^T ).size(), "Member is not a cached object member" );
	using Object = typename std::remove_cvref_t< typename[:std::meta::type_of( member ):] >::element_type;

	JSValue& cached { handle.m_cached[ index ] };
	const auto& native { handle.m_instance.get()->[:member:] };

	if ( !native )
	{
		JS_FreeValue( ctx, std::exchange( cached, JS_UNINITIALIZED ) );
		return JS_NULL;
	}

	const auto* cached_handle { bindingHandle< Object >( cached ) };
	const bool is_current { cached_handle != nullptr && cached_handle->m_instance == native };

	if ( is_current ) return JS_DupValue( ctx, cached );

	JSValue object { wrapNativeObject< Object >( ctx, native ) };

	if ( JS_IsException( object ) ) return object;

	JS_FreeValue( ctx, std::exchange( cached, object ) );

	return JS_DupValue( ctx, object );
}

template < typename T, std::meta::info member >
JSValue setCachedMember( JSContext* ctx, BindingHandle< T >& handle, JSValueConst value )
{
	constexpr auto index { cachedMemberIndex( ^^T, member ) };
	static_assert( index < cachedMembers( ^^T ).size(), "Member is not a cached object member" );
	using Member = std::remove_cvref_t< typename[:std::meta::type_of( member ):] >;

	auto native_e { convertFromJS< Member >( ctx, value ) };

	if ( !native_e.has_value() ) return JS_EXCEPTION;

	handle.m_instance.get()->[:member:] = std::move( native_e.value() );

	const JSValue replacement { JS_IsNull( value ) ? JS_UNINITIALIZED : JS_DupValue( ctx, value ) };
	JS_FreeValue( ctx, std::exchange( handle.m_cached[ index ], replacement ) );

	return JS_UNDEFINED;
}

template < typename T, std::meta::info member >
JSValue invokeGenericGetMemberUnchecked( JSContext* ctx, JSValueConst this_value, int, JSValueConst* )
{
	checkDataMemberBinding< member >();

	auto* handle { bindingHandle< T >( ctx, this_value ) };

	if ( handle == nullptr ) return JS_EXCEPTION;

	if constexpr ( isCachedMember( member ) )
	{
		return getCachedMember< T, member >( ctx, *handle );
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
		return setCachedMember< T, member >( ctx, *handle, argv[ 0 ] );
	}
	else
	{
		using Member = std::remove_cvref_t< typename[:std::meta::type_of( member ):] >;
		auto value_e { convertFromJS< Member >( ctx, argv[ 0 ] ) };

		if ( !value_e.has_value() ) return JS_EXCEPTION;

		handle->m_instance.get()->[:member:] = std::move( value_e.value() );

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
