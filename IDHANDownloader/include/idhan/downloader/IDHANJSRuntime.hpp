#pragma once

#include <folly/Executor.h>
#include <folly/coro/AsyncScope.h>
#include <folly/coro/Baton.h>
#include <folly/coro/Task.h>
#include <folly/executors/SequencedExecutor.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>

#include "bindings/promise/PendingPromise.hpp"
#include "idhan/downloader/handles/JSReturn.hpp"
#include "quickjs.h"

namespace idhan::js
{

struct JSExecutors
{
	folly::Executor::KeepAlive< folly::SequencedExecutor > js;
	folly::Executor::KeepAlive<> work;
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
		void operator()( JSContext* ptr ) const noexcept
		{
			if ( ptr )
			{
				JS_FreeContext( ptr );
			}
		}
	};

	// Owns memory and GC
	std::unique_ptr< JSRuntime, RuntimeDeleter > m_runtime;
	// Globals and execution
	std::unique_ptr< JSContext, ContextDeleter > m_context;

	std::optional< JSExecutors > m_executors;
	folly::coro::CancellableAsyncScope m_pending;
	bool m_pending_started { false };
	bool m_pending_joined { false };
	std::size_t m_pending_count {};
	folly::coro::Baton m_idle;
	JSJobErrorHandler m_job_error_handler;

	folly::coro::Task<> runPending( folly::coro::Task<> task );

	[[nodiscard]] JSReturn checkedResult( JSValue value, const char* message );
	void defineAccessor(
		const JSReturn& object,
		const char* name,
		JSValueConst getter,
		JSValueConst setter,
		int accessor_flag );

  public:

	IDHANJSRuntime();
	explicit IDHANJSRuntime( JSExecutors executors );
	~IDHANJSRuntime();

	[[nodiscard]] static std::shared_ptr< IDHANJSRuntime > fromContext( JSContext* context );

	[[nodiscard]] bool isAsync() const noexcept;
	[[nodiscard]] const JSExecutors& executors() const;

	void enter() const noexcept;
	void schedule( folly::coro::Task<> task );
	void drainJobs();
	void setJobErrorHandler( JSJobErrorHandler handler );
	folly::coro::Task<> waitIdle();
	folly::coro::Task<> shutdown();

	[[nodiscard]] JSContext* context() const noexcept;
	[[nodiscard]] JSRuntime* runtime() const noexcept;

	[[nodiscard]] JSReturn newObject();
	[[nodiscard]] JSReturn newObject( const JSReturn& prototype );
	[[nodiscard]] JSReturn newArray();
	[[nodiscard]] JSReturn newObjectProtoClass( JSValueConst prototype, JSClassID class_id );
	[[nodiscard]] JSReturn createUndefined() const;
	void setOpaque( const JSReturn& object, void* opaque ) const;

	[[nodiscard]] JSReturn getProperty( const JSReturn& object, JSAtom atom );
	[[nodiscard]] JSReturn getProperty( const JSReturn& object, const char* name );
	[[nodiscard]] JSReturn getPrototype( const JSReturn& object );
	[[nodiscard]] JSReturn getClassProto( JSClassID class_id );
	[[nodiscard]] JSAtom toAtom( const JSReturn& value );
	[[nodiscard]] JSAtom duplicateAtom( JSAtom atom ) const;

	void defineProperty( const JSReturn& object, JSAtom atom, const JSReturn& value, int flags = JS_PROP_C_W_E );
	void defineProperty( const JSReturn& object, const char* name, const JSReturn& value, int flags = JS_PROP_C_W_E );
	void defineMethod( const JSReturn& object, const char* name, JSCFunction* callback, int argument_count );
	void defineTag( const JSReturn& object, JSAtom tag_atom, const char* tag );
	void defineGetter( const JSReturn& object, const char* name, const JSReturn& getter );
	void defineSetter( const JSReturn& object, const char* name, const JSReturn& setter );
	[[nodiscard]] JSReturn call(
		const JSReturn& function,
		const JSReturn& receiver,
		int argument_count = 0,
		JSValueConst* arguments = nullptr );

	std::tuple< JSReturn, PendingPromise > createPromise();

	// Error generation
	JSReturn wrap( JSValue js_value );
	JSReturn propogateException();
	JSReturn createTypeError( std::string_view str );
	JSReturn getException();
	JSReturn throwException( JSReturn value );
	JSReturn throwNativeException( const std::exception_ptr& exception );
	JSReturn throwInternalException( const char* what );

	[[nodiscard]] JSReturn createIteratorPrototype( JSAtom iterator_atom );

	[[nodiscard]] bool isRegisteredClass( JSClassID class_id ) const;

	[[nodiscard]] int newClass( JSClassID class_id, const JSClassDef* definition ) const;
	void setClassProto( JSClassID class_id, const JSReturn& proto ) const;
	void setClassProto( JSClassID class_id, JSValue proto ) const;

	[[nodiscard]] JSReturn createConstructor( const char* name, JSCFunction* callback, int arg_count );

	[[nodiscard]] JSReturn createFunction( const char* name, JSCFunction* callback, int argument_count );

	[[nodiscard]] JSReturn getGlobalObject();

	void setConstructor( const JSReturn& constructor, const JSReturn& proto ) const;
};

} // namespace idhan::js
