#pragma once

#include <array>
#include <memory>
#include <meta>
#include <type_traits>
#include <utility>

#include "BindingClassID.hpp"
#include "quickjs.h"
#include "traits.hpp"

namespace idhan::js
{

//! Opaque payload of every bound JS object. The wrapper shares ownership of the native instance and owns
//! one counted reference per cached object member, released by the wrapper's finalizer.
template < typename T >
struct BindingHandle
{
	std::shared_ptr< T > m_instance;
	std::array< JSValue, cachedMembers( ^^T ).size() > m_cached;

	explicit BindingHandle( std::shared_ptr< T > instance ) : m_instance( std::move( instance ) )
	{
		m_cached.fill( JS_UNINITIALIZED );
	}
};

template < typename T >
consteval const char* bindingClassName()
{
	return std::define_static_string( std::meta::display_string_of( ^^T ) );
}

template < typename T >
bool isInstalledBindingClass( JSContext* ctx )
{
	return JS_IsRegisteredClass( JS_GetRuntime( ctx ), BindingClassID< T >::class_id.load() );
}

//! Returns nullptr without throwing when value is not a T wrapper.
template < typename T >
BindingHandle< T >* bindingHandle( JSValueConst value )
{
	return static_cast< BindingHandle< T >* >( JS_GetOpaque( value, BindingClassID< T >::class_id.load() ) );
}

//! Throws a TypeError on ctx and returns nullptr when value is not a T wrapper.
template < typename T >
BindingHandle< T >* bindingHandle( JSContext* ctx, JSValueConst value )
{
	if ( !isInstalledBindingClass< T >( ctx ) )
	{
		JS_ThrowTypeError( ctx, "%s is not installed in this runtime", bindingClassName< T >() );
		return nullptr;
	}

	return static_cast< BindingHandle< T >* >( JS_GetOpaque2( ctx, value, BindingClassID< T >::class_id.load() ) );
}

//! Throws a TypeError on ctx and returns nullptr when value is not a T wrapper.
template < typename T >
T* bindingInstance( JSContext* ctx, JSValueConst value )
{
	auto* handle { bindingHandle< T >( ctx, value ) };

	if ( handle == nullptr ) return nullptr;

	return handle->m_instance.get();
}

template < typename T >
JSValue wrapNativeObject( JSContext* ctx, std::shared_ptr< T > instance, JSValueConst prototype )
{
	static_assert( !std::is_const_v< T >, "Bound objects must be held as std::shared_ptr< T >, not a const T" );

	if ( !isInstalledBindingClass< T >( ctx ) )
	{
		return JS_ThrowInternalError( ctx, "%s is not installed in this runtime", bindingClassName< T >() );
	}

	auto handle { std::make_unique< BindingHandle< T > >( std::move( instance ) ) };
	JSValue object { JS_NewObjectProtoClass( ctx, prototype, BindingClassID< T >::class_id.load() ) };

	if ( JS_IsException( object ) ) return object;

	JS_SetOpaque( object, handle.release() );

	return object;
}

//! Wraps with the class prototype registered for T in this context.
template < typename T >
JSValue wrapNativeObject( JSContext* ctx, std::shared_ptr< T > instance )
{
	if ( !isInstalledBindingClass< T >( ctx ) )
	{
		return JS_ThrowInternalError( ctx, "%s is not installed in this runtime", bindingClassName< T >() );
	}

	JSValue prototype { JS_GetClassProto( ctx, BindingClassID< T >::class_id.load() ) };
	JSValue object { wrapNativeObject< T >( ctx, std::move( instance ), prototype ) };
	JS_FreeValue( ctx, prototype );

	return object;
}

} // namespace idhan::js
