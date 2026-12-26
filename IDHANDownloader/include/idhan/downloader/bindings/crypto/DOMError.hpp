#pragma once

#include <memory>
#include <string_view>
#include <utility>

#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::js::crypto
{

inline JSException domError(
	const std::shared_ptr< JSContext >& context,
	const char* name,
	const std::string_view message )
{
	auto* ctx { context.get() };
	JSValueHandle error { context, JS_NewError( ctx ) };
	if ( error.isException() ) return JSException::take( context );

	constexpr int flags { JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE };
	const int named { JS_DefinePropertyValueStr( ctx, error.get(), "name", JS_NewString( ctx, name ), flags ) };
	if ( named < 0 ) return JSException::take( context );

	const auto text { JS_NewStringLen( ctx, message.data(), message.size() ) };
	const int described { JS_DefinePropertyValueStr( ctx, error.get(), "message", text, flags ) };
	if ( described < 0 ) return JSException::take( context );

	return JSException { std::move( error ) };
}

} // namespace idhan::js::crypto
