#include "JSPromise.hpp"

#include <utility>

namespace idhan::js
{

JSPromise::JSPromise( JSValueHandle value ) : JSObject( std::move( value ) )
{}

std::optional< JSPromise > JSPromise::tryFromValue( JSValueHandle value )
{
	if ( !value.isObject() ) return std::nullopt;

	switch ( JS_PromiseState( value.context().get(), value.get() ) )
	{
		case JS_PROMISE_PENDING:
		case JS_PROMISE_FULFILLED:
		case JS_PROMISE_REJECTED:
			return JSPromise { std::move( value ) };
		default:
			return std::nullopt;
	}
}

std::expected< JSPromise, JSException > JSPromise::fromValue( JSValueHandle value )
{
	if ( value.isException() ) return std::unexpected { JSException::take( value.context() ) };

	auto context { value.context() };
	auto promise { tryFromValue( std::move( value ) ) };

	if ( !promise ) return std::unexpected { JSException::typeError( context, "Expected a JavaScript promise" ) };

	return std::move( *promise );
}

JSPromiseStateEnum JSPromise::state() const
{
	return JS_PromiseState( context().get(), get() );
}

std::optional< JSValueHandle > JSPromise::settledValue() const
{
	if ( state() == JS_PROMISE_PENDING ) return std::nullopt;

	return JSValueHandle { context(), JS_PromiseResult( context().get(), get() ) };
}

} // namespace idhan::js
