#pragma once

#include <exception>
#include <new>
#include <stdexcept>

#include "quickjs.h"

namespace idhan::js
{

// JS_EXCEPTION passes through unchanged, preserving the pending JavaScript error.
template < auto callback >
JSValue checkedBindingCallback( JSContext* ctx, JSValueConst value, int argc, JSValueConst* args )
{
	try
	{
		return callback( ctx, value, argc, args );
	}
	catch ( const std::bad_alloc& )
	{
		return JS_ThrowOutOfMemory( ctx );
	}
	catch ( const std::invalid_argument& error )
	{
		return JS_ThrowTypeError( ctx, "%s", error.what() );
	}
	catch ( const std::exception& error )
	{
		return JS_ThrowInternalError( ctx, "%s", error.what() );
	}
	catch ( ... )
	{
		return JS_ThrowInternalError( ctx, "Unknown native binding error" );
	}
}

} // namespace idhan::js
