#pragma once
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <utility>

#include "quickjs.h"

namespace idhan::js
{

template < typename T >
JSValue convertFrom( JSContext* ctx, const T&& value );

template <>
inline JSValue convertFrom< std::string >( JSContext* ctx, const std::string&& value )
{
	return JS_NewStringLen( ctx, value.data(), value.size() );
}

template < typename T >
inline JSValue convertOptional( JSContext* ctx, const std::optional< T >&& value )
{
	return value ? convertFrom< T >( ctx, std::move( value.value() ) ) : JS_NULL;
}

template <>
inline JSValue convertFrom< std::string_view >( JSContext* ctx, const std::string_view&& value )
{
	return JS_NewStringLen( ctx, value.data(), value.size() );
}

} // namespace idhan::js
