#pragma once

#include <exception>
#include <new>
#include <stdexcept>

#include "quickjs.h"

namespace idhan::js
{

inline JSValue illegalConstructor( JSContext* context, JSValueConst, int, JSValueConst* )
{
	return JS_ThrowTypeError( context, "Illegal constructor" );
}

//! Throws the JS equivalent of a native exception on ctx and returns JS_EXCEPTION.
inline JSValue throwNativeException( JSContext* ctx, const std::exception_ptr& error )
{
	try
	{
		std::rethrow_exception( error );
	}
	catch ( const std::bad_alloc& )
	{
		return JS_ThrowOutOfMemory( ctx );
	}
	catch ( const std::invalid_argument& exception )
	{
		return JS_ThrowTypeError( ctx, "%s", exception.what() );
	}
	catch ( const std::exception& exception )
	{
		return JS_ThrowInternalError( ctx, "%s", exception.what() );
	}
	catch ( ... )
	{
		return JS_ThrowInternalError( ctx, "Unknown native binding error" );
	}
}

// JS_EXCEPTION passes through unchanged, preserving the pending JavaScript error.
template < auto callback >
JSValue checkedBindingCallback( JSContext* ctx, JSValueConst value, int argc, JSValueConst* args )
{
	try
	{
		return callback( ctx, value, argc, args );
	}
	catch ( ... )
	{
		return throwNativeException( ctx, std::current_exception() );
	}
}

} // namespace idhan::js
