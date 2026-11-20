#include "IDHANJSRuntime.hpp"

#include <folly/coro/BlockingWait.h>
#include <spdlog/spdlog.h>

#include <new>
#include <stdexcept>
#include <utility>

#include "bindings/promise/PendingPromise.hpp"
#include "idhan/downloader/handles/JSReturn.hpp"

namespace idhan::js
{

static void logJobError( JSContext* context, JSValueConst error )
{
	const char* message { JS_ToCString( context, error ) };
	spdlog::error( "Uncaught exception in a JavaScript job: {}", message ? message : "<unprintable>" );
	JS_FreeCString( context, message );
}

folly::coro::Task<> IDHANJSRuntime::runPending( folly::coro::Task<> task )
{
	const auto result { co_await folly::coro::co_awaitTry( std::move( task ) ) };

	if ( result.hasException() )
	{
		spdlog::error( "Native call failed outside of JS runtime: {}", result.exception().what() );
	}

	--m_pending_count;

	if ( m_pending_count == 0 ) m_idle.post();
}

JSReturn IDHANJSRuntime::checkedResult( JSValue value, const char* message )
{
	if ( JS_IsException( value ) )
	{
		throw std::runtime_error( message );
	}

	return { shared_from_this(), value };
}

void IDHANJSRuntime::defineAccessor(
	const JSReturn& object,
	const char* name,
	JSValueConst getter,
	JSValueConst setter,
	int accessor_flag )
{
	const auto atom { JS_NewAtom( context(), name ) };

	if ( atom == JS_ATOM_NULL ) throw std::runtime_error( "Failed to create JS accessor atom" );

	const int flags {
		accessor_flag | JS_PROP_HAS_ENUMERABLE | JS_PROP_ENUMERABLE | JS_PROP_HAS_CONFIGURABLE | JS_PROP_CONFIGURABLE
	};
	const auto result { JS_DefineProperty( context(), object.m_value, atom, JS_UNDEFINED, getter, setter, flags ) };
	JS_FreeAtom( context(), atom );

	if ( result <= 0 ) throw std::runtime_error( "Failed to define JS accessor" );
}

IDHANJSRuntime::IDHANJSRuntime() : m_runtime( JS_NewRuntime() )
{
	if ( !m_runtime )
	{
		throw std::bad_alloc {};
	}

	m_context.reset( JS_NewContext( m_runtime.get() ) );

	if ( !m_context )
	{
		throw std::bad_alloc {};
	}

	JS_SetContextOpaque( m_context.get(), this );
	m_job_error_handler = logJobError;
}

IDHANJSRuntime::IDHANJSRuntime( JSExecutors executors ) : IDHANJSRuntime()
{
	m_executors.emplace( std::move( executors ) );
}

IDHANJSRuntime::~IDHANJSRuntime()
{
	if ( m_pending_started && !m_pending_joined ) folly::coro::blockingWait( m_pending.cancelAndJoinAsync() );
}

std::shared_ptr< IDHANJSRuntime > IDHANJSRuntime::fromContext( JSContext* context )
{
	auto* opaque { JS_GetContextOpaque( context ) };

	if ( !opaque ) throw std::runtime_error( "Failed to get context opaque" );

	return static_cast< IDHANJSRuntime* >( opaque )->shared_from_this();
}

bool IDHANJSRuntime::isAsync() const noexcept
{
	return m_executors.has_value();
}

const JSExecutors& IDHANJSRuntime::executors() const
{
	if ( !m_executors.has_value() ) throw std::logic_error( "This JS runtime was created without executors" );

	return m_executors.value();
}

void IDHANJSRuntime::enter() const noexcept
{
	JS_UpdateStackTop( m_runtime.get() );
}

void IDHANJSRuntime::schedule( folly::coro::Task<> task )
{
	if ( m_pending_joined ) throw std::logic_error( "This JS runtime has shut down" );

	auto pending { folly::coro::co_withExecutor( executors().js, runPending( std::move( task ) ) ) };

	++m_pending_count;
	m_pending_started = true;
	m_pending.add( std::move( pending ) );
}

void IDHANJSRuntime::drainJobs()
{
	while ( JS_IsJobPending( m_runtime.get() ) )
	{
		JSContext* job_context { nullptr };

		if ( JS_ExecutePendingJob( m_runtime.get(), &job_context ) >= 0 ) continue;

		const JSReturn error { job_context, JS_GetException( job_context ) };
		m_job_error_handler( job_context, error.m_value );
	}
}

void IDHANJSRuntime::setJobErrorHandler( JSJobErrorHandler handler )
{
	m_job_error_handler = handler ? std::move( handler ) : JSJobErrorHandler { logJobError };
}

folly::coro::Task<> IDHANJSRuntime::waitIdle()
{
	while ( m_pending_count > 0 )
	{
		m_idle.reset();
		co_await m_idle;
	}
}

folly::coro::Task<> IDHANJSRuntime::shutdown()
{
	if ( m_pending_joined ) co_return;

	m_pending_joined = true;
	co_await m_pending.cancelAndJoinAsync();
}

JSContext* IDHANJSRuntime::context() const noexcept
{
	return m_context.get();
}

JSRuntime* IDHANJSRuntime::runtime() const noexcept
{
	return m_runtime.get();
}

JSReturn IDHANJSRuntime::newObject()
{
	return checkedResult( JS_NewObject( context() ), "Failed to create new JS object" );
}

JSReturn IDHANJSRuntime::newObject( const JSReturn& prototype )
{
	return checkedResult(
		JS_NewObjectProto( context(), prototype.m_value ), "Failed to create JS object with prototype" );
}

JSReturn IDHANJSRuntime::newArray()
{
	return checkedResult( JS_NewArray( context() ), "Failed to create JS array" );
}

JSReturn IDHANJSRuntime::newObjectProtoClass( JSValueConst prototype, JSClassID class_id )
{
	return checkedResult(
		JS_NewObjectProtoClass( context(), prototype, class_id ), "Failed to create JS class object" );
}

JSReturn IDHANJSRuntime::createUndefined() const
{
	return { context(), JS_UNDEFINED };
}

void IDHANJSRuntime::setOpaque( const JSReturn& object, void* opaque ) const
{
	JS_SetOpaque( object.m_value, opaque );
}

JSReturn IDHANJSRuntime::getProperty( const JSReturn& object, JSAtom atom )
{
	return checkedResult( JS_GetProperty( context(), object.m_value, atom ), "Failed to read JS property" );
}

JSReturn IDHANJSRuntime::getProperty( const JSReturn& object, const char* name )
{
	return checkedResult( JS_GetPropertyStr( context(), object.m_value, name ), "Failed to read JS property" );
}

JSReturn IDHANJSRuntime::getPrototype( const JSReturn& object )
{
	return checkedResult( JS_GetPrototype( context(), object.m_value ), "Failed to read JS prototype" );
}

JSReturn IDHANJSRuntime::getClassProto( JSClassID class_id )
{
	return checkedResult( JS_GetClassProto( context(), class_id ), "Failed to read JS class prototype" );
}

JSAtom IDHANJSRuntime::toAtom( const JSReturn& value )
{
	const auto atom { JS_ValueToAtom( context(), value.m_value ) };

	if ( atom == JS_ATOM_NULL ) throw std::runtime_error( "Failed to create JS atom" );

	return atom;
}

JSAtom IDHANJSRuntime::duplicateAtom( JSAtom atom ) const
{
	return JS_DupAtom( context(), atom );
}

void IDHANJSRuntime::defineProperty( const JSReturn& object, JSAtom atom, const JSReturn& value, int flags )
{
	if ( JS_DefinePropertyValue( context(), object.m_value, atom, value.dupValue(), flags ) <= 0 )
	{
		throw std::runtime_error( "Failed to define JS property" );
	}
}

void IDHANJSRuntime::defineProperty( const JSReturn& object, const char* name, const JSReturn& value, int flags )
{
	if ( JS_DefinePropertyValueStr( context(), object.m_value, name, value.dupValue(), flags ) <= 0 )
	{
		throw std::runtime_error( "Failed to define JS property" );
	}
}

void IDHANJSRuntime::defineMethod( const JSReturn& object, const char* name, JSCFunction* callback, int argument_count )
{
	auto function { createFunction( name, callback, argument_count ) };
	defineProperty( object, name, function );
}

void IDHANJSRuntime::defineTag( const JSReturn& object, JSAtom tag_atom, const char* tag )
{
	auto text { checkedResult( JS_NewString( context(), tag ), "Failed to create JS type tag" ) };
	defineProperty( object, tag_atom, text, JS_PROP_CONFIGURABLE );
}

void IDHANJSRuntime::defineGetter( const JSReturn& object, const char* name, const JSReturn& getter )
{
	defineAccessor( object, name, getter.m_value, JS_UNDEFINED, JS_PROP_HAS_GET );
}

void IDHANJSRuntime::defineSetter( const JSReturn& object, const char* name, const JSReturn& setter )
{
	defineAccessor( object, name, JS_UNDEFINED, setter.m_value, JS_PROP_HAS_SET );
}

JSReturn IDHANJSRuntime::call(
	const JSReturn& function,
	const JSReturn& receiver,
	int argument_count,
	JSValueConst* arguments )
{
	return checkedResult(
		JS_Call( context(), function.m_value, receiver.m_value, argument_count, arguments ),
		"Failed to call JS function" );
}

std::tuple< JSReturn, PendingPromise > IDHANJSRuntime::createPromise()
{
	// func 0 is resolve, func 1 is reject
	JSValue funcs[ 2 ];
	JSReturn promise { shared_from_this(), JS_NewPromiseCapability( context(), funcs ) };

	PendingPromise pending_promise { wrap( funcs[ 0 ] ), wrap( funcs[ 1 ] ) };

	return std::make_tuple( std::move( promise ), std::move( pending_promise ) );
}

JSReturn IDHANJSRuntime::propogateException()
{
	return wrap( JS_EXCEPTION );
}

JSReturn IDHANJSRuntime::wrap( JSValue js_value )
{
	return JSReturn { shared_from_this(), js_value };
}

JSReturn IDHANJSRuntime::createTypeError( const std::string_view str )
{
	return wrap( JS_ThrowTypeError( context(), str.data() ) );
}

JSReturn IDHANJSRuntime::getException()
{
	return wrap( JS_GetException( context() ) );
}

JSReturn IDHANJSRuntime::throwException( JSReturn value )
{
	return wrap( JS_Throw( context(), value.release() ) );
}

JSReturn IDHANJSRuntime::throwNativeException( const std::exception_ptr& exception )
{
	try
	{
		std::rethrow_exception( exception );
	}
	catch ( std::exception& e )
	{
		return throwInternalException( e.what() );
	}
	catch ( ... )
	{
		return throwInternalException( "Unknown Exception" );
	}
}

JSReturn IDHANJSRuntime::throwInternalException( const char* what )
{
	return wrap( JS_ThrowInternalError( context(), what ) );
}

JSReturn IDHANJSRuntime::createIteratorPrototype( JSAtom iterator_atom )
{
	auto array { newArray() };
	auto iterator_method { getProperty( array, iterator_atom ) };
	auto iterator { call( iterator_method, array ) };
	auto array_iterator_prototype { getPrototype( iterator ) };
	auto iterator_prototype { getPrototype( array_iterator_prototype ) };
	return newObject( iterator_prototype );
}

bool IDHANJSRuntime::isRegisteredClass( const JSClassID class_id ) const
{
	return JS_IsRegisteredClass( runtime(), class_id );
}

int IDHANJSRuntime::newClass( const JSClassID class_id, const JSClassDef* definition ) const
{
	return JS_NewClass( runtime(), class_id, definition );
}

void IDHANJSRuntime::setClassProto( const JSClassID class_id, const JSReturn& proto ) const
{
	return setClassProto( class_id, proto.dupValue() );
}

void IDHANJSRuntime::setClassProto( const JSClassID class_id, const JSValue proto ) const
{
	return JS_SetClassProto( context(), class_id, proto );
}

JSReturn IDHANJSRuntime::createConstructor( const char* name, JSCFunction* callback, const int arg_count )
{
	JSValue constructor { JS_NewCFunction2( context(), callback, name, arg_count, JS_CFUNC_constructor, 0 ) };

	if ( JS_IsException( constructor ) ) throw std::runtime_error( "Failed to create new JS constructor" );

	return { shared_from_this(), constructor };
}

JSReturn IDHANJSRuntime::createFunction( const char* name, JSCFunction* callback, int argument_count )
{
	JSValue function { JS_NewCFunction( context(), callback, name, argument_count ) };

	if ( JS_IsException( function ) ) throw std::runtime_error( "Failed to create new JS function" );

	return JSReturn { shared_from_this(), function };
}

JSReturn IDHANJSRuntime::getGlobalObject()
{
	return checkedResult( JS_GetGlobalObject( context() ), "Failed to get global object" );
}

void IDHANJSRuntime::setConstructor( const JSReturn& constructor, const JSReturn& proto ) const
{
	if ( JS_SetConstructor( context(), constructor.m_value, proto.m_value ) < 0 )
	{
		throw std::runtime_error( "Failed to link JS constructor and prototype" );
	}
}

} // namespace idhan::js
