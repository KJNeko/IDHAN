#include "JSFunc.hpp"

#include <stdexcept>
#include <utility>

namespace idhan::js
{

JSFunc::JSFunc( JSValueHandle value ) : JSObject( std::move( value ) )
{}

std::expected< JSFunc, JSException > JSFunc::fromValue( JSValueHandle value )
{
	if ( value.isException() ) return std::unexpected { JSException::take( value.context() ) };

	if ( !value.isFunction() )
		return std::unexpected { JSException::typeError( value.context(), "Expected a callable JavaScript value" ) };

	return JSFunc { std::move( value ) };
}

std::expected< JSFunc, JSException > JSFunc::createNative(
	const std::shared_ptr< JSContext >& context,
	const char* name,
	JSCFunction* callback,
	int argument_count,
	JSCFunctionEnum kind )
{
	if ( !context ) return std::unexpected { JSException { "JavaScript function requires a context" } };

	return checked( context, JS_NewCFunction2( context.get(), callback, name, argument_count, kind, 0 ) )
	    .and_then( JSFunc::fromValue );
}

std::expected< JSFunc, JSException > JSFunc::create(
	const std::shared_ptr< JSContext >& context,
	const char* name,
	JSCFunction* callback,
	int argument_count )
{
	return createNative( context, name, callback, argument_count, JS_CFUNC_generic );
}

std::expected< JSFunc, JSException > JSFunc::createConstructor(
	const std::shared_ptr< JSContext >& context,
	const char* name,
	JSCFunction* callback,
	int argument_count )
{
	return createNative( context, name, callback, argument_count, JS_CFUNC_constructor );
}

std::expected< JSValueHandle, JSException > JSFunc::call( int argc, JSValueConst* argv ) const
{
	return checked( context(), JS_Call( context().get(), get(), JS_UNDEFINED, argc, argv ) );
}

std::expected< JSValueHandle, JSException > JSFunc::callWithReceiver(
	const JSValueHandle& receiver,
	int argc,
	JSValueConst* argv ) const
{
	auto runtime_e { requireSameRuntime( receiver ) };

	if ( !runtime_e.has_value() ) return std::unexpected { std::move( runtime_e.error() ) };

	return checked( context(), JS_Call( context().get(), get(), receiver.get(), argc, argv ) );
}

std::expected< void, JSException > JSFunc::setConstructor( const JSObject& prototype ) const
{
	auto runtime_e { requireSameRuntime( prototype ) };

	if ( !runtime_e.has_value() ) return std::unexpected { std::move( runtime_e.error() ) };

	if ( !JS_IsConstructor( context().get(), get() ) )
	{
		return std::unexpected { JSException::typeError( context(), "JavaScript function is not a constructor" ) };
	}

	if ( JS_SetConstructor( context().get(), get(), prototype.get() ) < 0 )
	{
		return std::unexpected { JSException::take( context() ) };
	}

	return {};
}

} // namespace idhan::js
