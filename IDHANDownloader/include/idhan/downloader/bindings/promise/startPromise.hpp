#pragma once

#include <folly/OperationCancelled.h>
#include <folly/Try.h>
#include <folly/coro/CurrentExecutor.h>
#include <folly/coro/Task.h>

#include <exception>
#include <memory>
#include <type_traits>
#include <utility>

#include "PendingPromise.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/reflect/callback.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
JSValue convertFromNative( JSContext* ctx, T&& value );

template < typename T >
std::expected< JSValueHandle, JSException > settledValue(
	std::shared_ptr< IDHANJSRuntime > ctx,
	folly::Try< T >&& result )
{
	if ( result.hasException() )
	{
		throwNativeException( ctx->context(), result.exception().to_exception_ptr() );
		return std::unexpected { JSException::take( ctx->sharedContext() ) };
	}

	if constexpr ( std::is_void_v< T > )
	{
		return ctx->createUndefined();
	}
	else
	{
		auto value { ctx->wrap( convertFromNative( ctx->context(), std::move( result ).value() ) ) };

		if ( value.isException() ) return std::unexpected { JSException::take( ctx->sharedContext() ) };

		return value;
	}
}

template < typename T >
folly::coro::Task<> settlePromise(
	folly::coro::Task< T > task,
	PendingPromise pending,
	[[maybe_unused]] std::shared_ptr< const void > keep_alive )
{
	folly::Executor::KeepAlive<> work;

	{
		const auto runtime { pending.runtime().lock() };

		if ( !runtime ) co_return;

		const auto& executors { runtime->executors() };

		if ( !executors ) co_return;

		work = executors->work;
	}

	auto result {
		co_await folly::coro::co_awaitTry( folly::coro::co_withExecutor( std::move( work ), std::move( task ) ) )
	};
	const auto& token { co_await folly::coro::co_current_cancellation_token };

	if ( token.isCancellationRequested() ) co_return;

	const auto runtime { pending.runtime().lock() };

	if ( !runtime ) co_return;

	runtime->enter();

	auto value_e { [ & ]() -> std::expected< JSValueHandle, JSException >
	               {
					   try
					   {
						   return settledValue( runtime, std::move( result ) );
					   }
					   catch ( ... )
					   {
						   throwNativeException( runtime->context(), std::current_exception() );
						   return std::unexpected { JSException::take( runtime->sharedContext() ) };
					   }
				   }() };

	auto settled_e {
		value_e.has_value() ? pending.resolve( std::move( *value_e ) ) : pending.reject( std::move( value_e.error() ) )
	};

	if ( !settled_e.has_value() ) runtime->reportJobError( settled_e.error() );

	runtime->drainJobs();
}

template < typename T >
JSValue startPromise( JSContext* ctx, folly::coro::Task< T > task, std::shared_ptr< const void > keep_alive )
{
	const auto runtime { IDHANJSRuntime::fromContext( ctx ) };

	if ( !runtime ) return JS_ThrowInternalError( ctx, "This JS context has no IDHAN runtime" );

	if ( !runtime->isAsync() )
	{
		return JS_ThrowInternalError( ctx, "This JS runtime cannot run asynchronous native calls" );
	}

	auto promise_e { runtime->createPromise() };

	if ( !promise_e.has_value() ) return std::move( promise_e.error() ).raise( ctx );

	auto& [ promise, pending_promise ] { *promise_e };

	auto scheduled_e { runtime->schedule(
		settlePromise< T >( std::move( task ), std::move( pending_promise ), std::move( keep_alive ) ) ) };

	if ( !scheduled_e.has_value() ) return std::move( scheduled_e.error() ).raise( ctx );

	return promise.release();
}

template < typename T >
JSValueHandle startPromise(
	const std::shared_ptr< JSContext >& context,
	folly::coro::Task< T > task,
	std::shared_ptr< const void > keep_alive = {} )
{
	return JSValueHandle { context, startPromise( context.get(), std::move( task ), std::move( keep_alive ) ) };
}

} // namespace idhan::js
