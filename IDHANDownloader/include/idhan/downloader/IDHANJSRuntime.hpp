#pragma once

#include <folly/ExceptionWrapper.h>
#include <folly/Executor.h>
#include <folly/coro/AsyncScope.h>
#include <folly/coro/Baton.h>
#include <folly/coro/Task.h>
#include <folly/executors/SequencedExecutor.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "bindings/promise/PendingPromise.hpp"
#include "idhan/downloader/handles/JSPromise.hpp"
#include "quickjs.h"

namespace idhan::network
{
class NetworkContext;
}

namespace idhan::js
{

struct JSExecutors
{
	folly::Executor::KeepAlive< folly::SequencedExecutor > js;
	folly::Executor::KeepAlive<> work;
	std::shared_ptr< network::NetworkContext > network {};
};

using JSJobErrorHandler = std::function< void( JSContext*, JSValueConst ) >;

class IDHANJSRuntime : public std::enable_shared_from_this< IDHANJSRuntime >
{
	struct RuntimeDeleter
	{
		void operator()( JSRuntime* ptr ) const noexcept { JS_FreeRuntime( ptr ); }
	};

	struct ContextDeleter
	{
		std::shared_ptr< JSRuntime > runtime;

		void operator()( JSContext* ptr ) const noexcept
		{
			if ( ptr )
			{
				JS_FreeContext( ptr );
			}
		}
	};

	// Owns memory and GC
	std::shared_ptr< JSRuntime > m_runtime {};
	// Globals and execution
	std::shared_ptr< JSContext > m_context {};

	std::optional< JSExecutors > m_executors {};
	folly::coro::CancellableAsyncScope m_pending {};
	bool m_pending_started { false };
	bool m_pending_joined { false };
	std::size_t m_pending_count {};
	folly::coro::Baton m_idle {};
	std::weak_ptr< folly::coro::Baton > m_idle_notification {};
	std::vector< std::weak_ptr< folly::coro::Baton > > m_progress;
	JSJobErrorHandler m_job_error_handler {};
	std::shared_ptr< bool > m_request_deferred {};

	folly::coro::Task<> runPending( folly::coro::Task<> task );


  public:

	IDHANJSRuntime();
	explicit IDHANJSRuntime(
		JSExecutors executors,
		std::weak_ptr< folly::coro::Baton > idle_notification = {},
		std::shared_ptr< bool > request_deferred = {} );
	~IDHANJSRuntime();

	[[nodiscard]] static std::shared_ptr< IDHANJSRuntime > fromContext( JSContext* context );

	[[nodiscard]] bool isAsync() const noexcept;
	[[nodiscard]] const std::optional< JSExecutors >& executors() const noexcept;

	[[nodiscard]] std::shared_ptr< network::NetworkContext > networkContext() const;

	void enter() const noexcept;
	void recordTaskError( const folly::exception_wrapper& error ) noexcept;
	[[nodiscard]] std::expected< void, JSException > schedule( folly::coro::Task<> task );
	void drainJobs();
	void reportJobError( const JSException& error );
	void setJobErrorHandler( JSJobErrorHandler handler );
	[[nodiscard]] bool hasPendingWork() const noexcept;
	folly::coro::Task<> waitIdle();
	folly::coro::Task<> waitForProgress();
	folly::coro::Task<> shutdown();

	[[nodiscard]] JSContext* context() const noexcept;
	[[nodiscard]] std::shared_ptr< JSContext > sharedContext() const noexcept;
	[[nodiscard]] JSRuntime* runtime() const noexcept;

	[[nodiscard]] JSValueHandle createUndefined() const;

	[[nodiscard]] std::expected< JSObject, JSException > getClassProto( JSClassID class_id );

	std::expected< std::tuple< JSPromise, PendingPromise >, JSException > createPromise();

	// Error generation
	JSValueHandle wrap( JSValue js_value );

	[[nodiscard]] bool isRegisteredClass( JSClassID class_id ) const;

	[[nodiscard]] int newClass( JSClassID class_id, const JSClassDef* definition ) const;
	[[nodiscard]] std::expected< void, JSException > setClassProto( JSClassID class_id, const JSObject& proto ) const;
};

} // namespace idhan::js
