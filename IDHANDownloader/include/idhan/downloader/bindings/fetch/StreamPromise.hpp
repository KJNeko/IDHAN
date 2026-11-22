#pragma once

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js::fetch
{

inline JSValueHandle completeStreamPromise(
	const std::shared_ptr< JSContext >& context,
	std::expected< JSValueHandle, JSException > value_e )
{
	const auto runtime { IDHANJSRuntime::fromContext( context.get() ) };
	auto promise_e { runtime->createPromise() };
	if ( !promise_e.has_value() )
		return JSValueHandle { context, std::move( promise_e.error() ).raise( context.get() ) };

	auto& [ promise, pending ] { *promise_e };
	auto completed_e {
		value_e.has_value() ? pending.resolve( std::move( *value_e ) ) : pending.reject( std::move( value_e.error() ) )
	};
	if ( !completed_e.has_value() )
		return JSValueHandle { context, std::move( completed_e.error() ).raise( context.get() ) };

	return std::move( promise );
}

inline JSValueHandle rejectStreamPromise( const JSObject& receiver, const char* message )
{
	const auto& context { receiver.context() };
	return completeStreamPromise( context, std::unexpected { JSException::typeError( context, message ) } );
}

inline JSValue illegalStreamConstructor( JSContext* context, JSValueConst, int, JSValueConst* )
{
	return JS_ThrowTypeError( context, "Illegal constructor" );
}

} // namespace idhan::js::fetch
