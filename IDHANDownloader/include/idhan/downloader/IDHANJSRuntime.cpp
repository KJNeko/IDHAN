#include "IDHANJSRuntime.hpp"

#include <folly/CancellationToken.h>
#include <folly/OperationCancelled.h>
#include <folly/coro/BlockingWait.h>
#include <folly/coro/CurrentExecutor.h>
#include <spdlog/spdlog.h>

#include <new>
#include <stdexcept>
#include <utility>

#include "bindings/fetch/NetworkContext.hpp"
#include "bindings/promise/PendingPromise.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"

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
	auto progress { std::move( m_progress ) };
	m_progress.clear();
	for ( const auto& item : progress )
	{
		const auto waiter { item.lock() };
		if ( waiter ) waiter->post();
	}

	if ( !hasPendingWork() )
	{
		m_idle.post();
		const auto notification { m_idle_notification.lock() };
		if ( notification ) notification->post();
	}
}

IDHANJSRuntime::IDHANJSRuntime() : m_runtime( JS_NewRuntime(), RuntimeDeleter {} )
{
	if ( !m_runtime )
	{
		throw std::bad_alloc {};
	}

	m_context = std::shared_ptr< JSContext > { JS_NewContext( m_runtime.get() ), ContextDeleter { m_runtime } };

	if ( !m_context )
	{
		throw std::bad_alloc {};
	}

	JS_SetContextOpaque( m_context.get(), this );
	m_job_error_handler = logJobError;
}

IDHANJSRuntime::IDHANJSRuntime(
	JSExecutors executors,
	std::weak_ptr< folly::coro::Baton > idle_notification,
	std::shared_ptr< bool > request_deferred ) :
  IDHANJSRuntime()
{
	m_executors.emplace( std::move( executors ) );
	m_idle_notification = std::move( idle_notification );
	m_request_deferred = std::move( request_deferred );
}

IDHANJSRuntime::~IDHANJSRuntime()
{
	if ( m_pending_started && !m_pending_joined ) folly::coro::blockingWait( m_pending.cancelAndJoinAsync() );

	JS_SetContextOpaque( context(), nullptr );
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

const std::optional< JSExecutors >& IDHANJSRuntime::executors() const noexcept
{
	return m_executors;
}

std::shared_ptr< network::NetworkContext > IDHANJSRuntime::networkContext() const
{
	if ( m_executors && m_executors->network ) return m_executors->network;

	return network::ctx();
}

void IDHANJSRuntime::enter() const noexcept
{
	JS_UpdateStackTop( m_runtime.get() );
}

void IDHANJSRuntime::recordTaskError( const folly::exception_wrapper& error ) noexcept
{
	if ( !m_request_deferred ) return;

	if ( error.is_compatible_with< network::RequestDeferred >() ) *m_request_deferred = true;
}

std::expected< void, JSException > IDHANJSRuntime::schedule( folly::coro::Task<> task )
{
	if ( m_pending_joined ) return std::unexpected { JSException { "This JS runtime has shut down" } };

	if ( !m_executors ) return std::unexpected { JSException { "This JS runtime has no executors" } };

	auto pending { folly::coro::co_withExecutor( m_executors->js, runPending( std::move( task ) ) ) };

	++m_pending_count;
	m_pending_started = true;
	m_pending.add( std::move( pending ) );
	return {};
}

void IDHANJSRuntime::drainJobs()
{
	while ( JS_IsJobPending( m_runtime.get() ) )
	{
		JSContext* job_context { nullptr };

		if ( JS_ExecutePendingJob( m_runtime.get(), &job_context ) >= 0 ) continue;

		const JSValueHandle error { job_context, JS_GetException( job_context ) };
		m_job_error_handler( job_context, error.get() );
	}
}

void IDHANJSRuntime::reportJobError( const JSException& error )
{
	const auto& value { error.value() };

	if ( value.context() )
	{
		m_job_error_handler( context(), value.get() );
		return;
	}

	spdlog::error( "{}", error.describe() );
}

void IDHANJSRuntime::setJobErrorHandler( JSJobErrorHandler handler )
{
	m_job_error_handler = handler ? std::move( handler ) : JSJobErrorHandler { logJobError };
}

bool IDHANJSRuntime::hasPendingWork() const noexcept
{
	return m_pending_count != 0;
}

folly::coro::Task<> IDHANJSRuntime::waitForProgress()
{
	if ( m_pending_count == 0 ) throw std::runtime_error { "Parser promise is pending with no native work" };

	auto waiter { std::make_shared< folly::coro::Baton >() };
	m_progress.push_back( waiter );
	co_await *waiter;
}

folly::coro::Task<> IDHANJSRuntime::waitIdle()
{
	const auto& token { co_await folly::coro::co_current_cancellation_token };
	const folly::CancellationCallback cancel { token, [ this ] { m_pending.requestCancellation(); } };
	while ( m_pending_count > 0 )
	{
		m_idle.reset();
		co_await m_idle;
	}

	if ( token.isCancellationRequested() ) throw folly::OperationCancelled {};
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

std::shared_ptr< JSContext > IDHANJSRuntime::sharedContext() const noexcept
{
	return m_context;
}

JSRuntime* IDHANJSRuntime::runtime() const noexcept
{
	return m_runtime.get();
}

JSValueHandle IDHANJSRuntime::createUndefined() const
{
	return { context(), JS_UNDEFINED };
}

std::expected< JSObject, JSException > IDHANJSRuntime::getClassProto( JSClassID class_id )
{
	return JSObject::fromValue( wrap( JS_GetClassProto( context(), class_id ) ) );
}

std::expected< std::tuple< JSPromise, PendingPromise >, JSException > IDHANJSRuntime::createPromise()
{
	JSValue funcs[ 2 ];
	auto raw_promise { wrap( JS_NewPromiseCapability( context(), funcs ) ) };

	if ( raw_promise.isException() ) return std::unexpected { JSException::take( sharedContext() ) };

	auto resolve { wrap( funcs[ 0 ] ) };
	auto reject { wrap( funcs[ 1 ] ) };
	auto promise_e { JSPromise::fromValue( std::move( raw_promise ) ) };

	if ( !promise_e.has_value() ) return std::unexpected { std::move( promise_e.error() ) };

	auto pending_e { PendingPromise::create( std::move( resolve ), std::move( reject ) ) };

	if ( !pending_e.has_value() ) return std::unexpected { std::move( pending_e.error() ) };

	return std::make_tuple( std::move( *promise_e ), std::move( *pending_e ) );
}

JSValueHandle IDHANJSRuntime::wrap( JSValue js_value )
{
	return JSValueHandle { shared_from_this(), js_value };
}

bool IDHANJSRuntime::isRegisteredClass( const JSClassID class_id ) const
{
	return JS_IsRegisteredClass( runtime(), class_id );
}

int IDHANJSRuntime::newClass( const JSClassID class_id, const JSClassDef* definition ) const
{
	return JS_NewClass( runtime(), class_id, definition );
}

std::expected< void, JSException > IDHANJSRuntime::setClassProto( const JSClassID class_id, const JSObject& proto )
	const
{
	if ( JS_GetRuntime( proto.context().get() ) != runtime() )
	{
		return std::unexpected {
			JSException::typeError( sharedContext(), "JavaScript prototype belongs to another runtime" )
		};
	}

	JS_SetClassProto( context(), class_id, proto.dupValue() );
	return {};
}

} // namespace idhan::js
