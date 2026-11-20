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
#include "idhan/downloader/handles/JSReturn.hpp"
#include "quickjs.h"

namespace idhan::js
{

template < typename T >
JSValue convertFromNative( JSContext* ctx, T&& value );

template < typename T >
JSReturn settledValue( std::shared_ptr< IDHANJSRuntime > ctx, folly::Try< T >&& result )
{
	if ( result.hasException() ) return throwNativeException( ctx, result.exception().to_exception_ptr() );

	if constexpr ( std::is_void_v< T > )
	{
		return ctx->createUndefined();
	}
	else
	{
		return convertFromNative( ctx, std::move( result ).value() );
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

		work = runtime->executors().work;
	}

	auto result {
		co_await folly::coro::co_awaitTry( folly::coro::co_withExecutor( std::move( work ), std::move( task ) ) )
	};
	const auto& token { co_await folly::coro::co_current_cancellation_token };

	if ( token.isCancellationRequested() ) co_return;

	const auto runtime { pending.runtime().lock() };

	if ( !runtime ) co_return;

	runtime->enter();

	try
	{
		JSReturn value { settledValue( runtime, std::move( result ) ) };

		if ( value.isException() )
		{
			pending.reject( std::move( value ) );
		}

		pending.resolve( std::move( value ) );
	}
	catch ( std::exception& e )
	{
		pending.reject( runtime->throwInternalException( e.what() ) );
	}
	catch ( ... )
	{
		pending.reject( runtime->throwNativeException( std::current_exception() ) );
	}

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

	const auto& [ promise, pending_promise ] { ctx->createPromise() };

	if ( promise.isException() )
	{
		return promise.m_promise.release();
	}

	runtime->schedule( settlePromise< T >( std::move( task ), std::move( pending_promise ), std::move( keep_alive ) ) );

	return promise.release();
}

} // namespace idhan::js
