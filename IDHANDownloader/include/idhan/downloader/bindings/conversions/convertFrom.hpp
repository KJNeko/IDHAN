#pragma once
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <utility>

#include "idhan/downloader/bindings/reflect/BindingClassID.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
JSValue convertFrom( JSContext* ctx, T&& value )
{
	static_assert( false, missingConverterMessage< T >() );
}

template <>
inline JSValue convertFrom< std::string >( JSContext* ctx, std::string&& value )
{
	return JS_NewStringLen( ctx, value.data(), value.size() );
}

template < typename T >
inline JSValue convertOptional( JSContext* ctx, std::optional< T >&& value )
{
	return value ? convertFrom< T >( ctx, std::move( value.value() ) ) : JS_NULL;
}

template <>
inline JSValue convertFrom< std::string_view >( JSContext* ctx, std::string_view&& value )
{
	return JS_NewStringLen( ctx, value.data(), value.size() );
}

template < typename T >
JSValue wrapNativeObject( JSContext* ctx, std::unique_ptr< T > instance )
{
	JSValue object { JS_NewObjectClass( ctx, BindingClassID< T >::class_id ) };

	if ( JS_IsException( object ) ) return JS_EXCEPTION;

	JS_SetOpaque( object, instance.release() );

	return object;
}

template <>
inline JSValue convertFrom< URL >( JSContext* ctx, URL&& value )
{
	return wrapNativeObject( ctx, std::make_unique< URL >( std::move( value ) ) );
}

} // namespace idhan::js
