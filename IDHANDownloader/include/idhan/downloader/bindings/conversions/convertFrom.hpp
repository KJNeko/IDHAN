#pragma once
#include <cstddef>
#include <concepts>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "convertTo.hpp"
#include "idhan/downloader/bindings/URL.hpp"
#include "idhan/downloader/bindings/reflect/BindingClassID.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
JSValue convertFrom( JSContext* ctx, T&& value )
{
	if constexpr ( std::same_as< T, bool > )
	{
		return JS_NewBool( ctx, value );
	}
	else if constexpr ( std::integral< T > || std::floating_point< T > )
	{
		return JS_NewFloat64( ctx, static_cast< double >( value ) );
	}
	else
	{
		static_assert( false, missingConverterMessage< T >() );
	}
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

template <>
inline JSValue convertFrom< std::vector< std::string > >( JSContext* ctx, std::vector< std::string >&& values )
{
	JSValue array { JS_NewArray( ctx ) };

	if ( JS_IsException( array ) ) return JS_EXCEPTION;

	for ( std::size_t index {}; index < values.size(); ++index )
	{
		const auto& value { values[ index ] };
		JSValue text { JS_NewStringLen( ctx, value.data(), value.size() ) };

		if ( JS_IsException( text ) )
		{
			JS_FreeValue( ctx, array );
			return JS_EXCEPTION;
		}

		if ( JS_SetPropertyInt64( ctx, array, static_cast< int64_t >( index ), text ) < 0 )
		{
			JS_FreeValue( ctx, array );
			return JS_EXCEPTION;
		}
	}

	return array;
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
