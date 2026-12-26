#pragma once

#include <meta>
#include <type_traits>
#include <utility>

#include "BindingHandle.hpp"
#include "callback.hpp"
#include "idhan/downloader/bindings/conversions/convertFromJS.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "quickjs.h"
#include "traits.hpp"

namespace idhan::js
{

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

	using Member = std::remove_cvref_t< typename[:std::meta::type_of( member ):] >;
	auto value_e { convertFromJS< Member >( ctx, argv[ 0 ] ) };

	if ( !value_e.has_value() ) return std::move( value_e.error() ).raise( ctx );

	handle->m_instance.get()->[:member:] = std::move( *value_e );

	if constexpr ( isCachedMember( member ) )
	{
		constexpr auto index { cachedMemberIndex( ^^T, member ) };
		static_assert( index < cachedMembers( ^^T ).size(), "Member is not a cached object member" );

		if ( JS_IsNull( argv[ 0 ] ) )
		{
			handle->m_cached[ index ] = JSMemberValue {};
		}
		else
		{
			const auto value { JSValueHandle::duplicateOf( ctx, argv[ 0 ] ) };
			handle->m_cached[ index ] = JSMemberValue { value };
		}
	}

	return JS_UNDEFINED;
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
