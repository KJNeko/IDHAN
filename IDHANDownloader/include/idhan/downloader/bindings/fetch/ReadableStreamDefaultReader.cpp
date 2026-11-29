#include "ReadableStreamDefaultReader.hpp"

#include "ByteStreamSource.hpp"
#include "ReadableStream.hpp"
#include "StreamPromise.hpp"

#include <folly/CancellationToken.h>
#include <folly/Try.h>
#include <folly/coro/Task.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "idhan/downloader/bindings/reflect/callback.hpp"

namespace idhan::js::fetch
{

static JSValueHandle readResult( IDHANJSRuntime& runtime, const std::span< const std::byte > bytes )
{
	const auto& context { runtime.sharedContext() };
	auto* ctx { context.get() };
	JSValueHandle result { context, JS_NewObject( ctx ) };
	if ( result.isException() ) return std::move( result );

	JSValue value { JS_UNDEFINED };
	if ( !bytes.empty() )
	{
		const auto* data { reinterpret_cast< const std::uint8_t* >( bytes.data() ) };
		JSValueHandle buffer { context, JS_NewArrayBufferCopy( ctx, data, bytes.size() ) };
		if ( buffer.isException() ) return std::move( buffer );

		std::array< JSValue, 3 > arguments { { buffer.get(), JS_UNDEFINED, JS_UNDEFINED } };
		value = JS_NewTypedArray( ctx, arguments.size(), arguments.data(), JS_TYPED_ARRAY_UINT8 );
		if ( JS_IsException( value ) ) return JSValueHandle { context, value };
	}

	if ( JS_DefinePropertyValueStr( ctx, result.get(), "value", value, JS_PROP_C_W_E ) < 0 )
		return JSValueHandle { context, JS_EXCEPTION };

	if ( JS_DefinePropertyValueStr( ctx, result.get(), "done", JS_NewBool( ctx, bytes.empty() ), JS_PROP_C_W_E ) < 0 )
		return JSValueHandle { context, JS_EXCEPTION };

	return std::move( result );
}

ReadableStreamDefaultReader::ReadableStreamDefaultReader(
	std::shared_ptr< ReadableStream > stream,
	const bool iterator ) :
  m_stream( std::move( stream ) ),
  m_iterator( iterator )
{}

JSValueHandle ReadableStreamDefaultReader::read( const JSObject& receiver )
{
	if ( !m_stream && !m_iterator ) return rejectStreamPromise( receiver, "Reader lock was released" );

	if ( m_stream ) m_stream->m_used = true;

	return enqueue( receiver, Operation::read );
}

JSValueHandle ReadableStreamDefaultReader::cancel( const JSObject& receiver )
{
	if ( !m_stream ) return rejectStreamPromise( receiver, "Reader lock was released" );

	m_stream->cancelSource();
	return enqueue( receiver, Operation::cancel );
}

void ReadableStreamDefaultReader::unlock() noexcept
{
	if ( !m_stream ) return;

	m_stream->m_locked = false;
	m_stream.reset();
}

void ReadableStreamDefaultReader::releaseLock()
{
	if ( !m_requests.empty() ) throw std::invalid_argument { "Reader has pending reads" };

	unlock();
}

JSValueHandle ReadableStreamDefaultReader::closeIterator( const JSObject& receiver )
{
	if ( !m_requests.empty() ) return enqueue( receiver, Operation::close_iterator );

	if ( m_stream ) m_stream->cancelSource();

	unlock();
	const auto& context { receiver.context() };
	const auto runtime { IDHANJSRuntime::fromContext( context.get() ) };
	auto result { readResult( *runtime, {} ) };
	if ( result.isException() ) return completeStreamPromise( context, std::unexpected { JSException::take( context ) } );

	return completeStreamPromise( context, std::move( result ) );
}

JSValueHandle ReadableStreamDefaultReader::enqueue( const JSObject& receiver, const Operation operation )
{
	const auto& context { receiver.context() };
	const auto runtime { IDHANJSRuntime::fromContext( context.get() ) };
	const auto& executors { runtime->executors() };
	if ( !executors ) return rejectStreamPromise( receiver, "This JS runtime cannot run asynchronous native calls" );

	auto promise_e { runtime->createPromise() };
	if ( !promise_e.has_value() )
		return JSValueHandle { context, std::move( promise_e.error() ).raise( context.get() ) };

	auto& [ promise, pending ] { *promise_e };
	m_requests.emplace_back( operation, std::move( pending ) );
	if ( !m_running )
	{
		m_running = true;
		auto scheduled_e { runtime->schedule( drain( shared_from_this(), runtime, executors->work ) ) };
		if ( !scheduled_e.has_value() )
		{
			m_running = false;
			m_requests.pop_back();
			return JSValueHandle { context, std::move( scheduled_e.error() ).raise( context.get() ) };
		}
	}

	return std::move( promise );
}

folly::coro::Task<> ReadableStreamDefaultReader::drain(
	std::shared_ptr< ReadableStreamDefaultReader > reader,
	std::weak_ptr< IDHANJSRuntime > weak_runtime,
	folly::Executor::KeepAlive<> work )
{
	const auto& token { co_await folly::coro::co_current_cancellation_token };
	while ( !reader->m_requests.empty() )
	{
		const auto operation { reader->m_requests.front().operation };
		const auto stream { reader->m_stream };
		const auto source { stream ? stream->m_source : nullptr };
		folly::Try< std::vector< std::byte > > result { std::vector< std::byte > {} };
		if ( operation == Operation::read && source )
			result = co_await folly::coro::co_awaitTry( folly::coro::co_withExecutor( work, source->read() ) );

		if ( token.isCancellationRequested() ) break;

		const auto runtime { weak_runtime.lock() };
		if ( !runtime ) break;

		runtime->enter();
		auto request { std::move( reader->m_requests.front() ) };
		reader->m_requests.pop_front();

		if ( operation == Operation::close_iterator && stream ) stream->cancelSource();

		if ( result.hasException() && stream->m_source )
		{
			stream->m_error = result.exception().to_exception_ptr();
			stream->cancelSource();
		}

		const auto error { stream ? stream->m_error : nullptr };
		const bool cancelled { stream && !stream->m_source };
		const auto bytes {
			!cancelled && result.hasValue() ? std::span< const std::byte > { result.value() } : std::span< const std::byte > {}
		};
		if ( operation == Operation::close_iterator || ( reader->m_iterator && bytes.empty() ) ) reader->unlock();

		JSValueHandle value { runtime->sharedContext() };
		if ( error ) value = runtime->wrap( throwNativeException( runtime->context(), error ) );
		else if ( operation != Operation::cancel ) value = readResult( *runtime, bytes );

		auto completed_e {
			value.isException() ? request.promise.reject( JSException::take( runtime->sharedContext() ) )
			                    : request.promise.resolve( std::move( value ) )
		};
		if ( !completed_e.has_value() ) runtime->reportJobError( completed_e.error() );

		runtime->drainJobs();
	}

	reader->m_requests.clear();
	reader->m_running = false;
}

} // namespace idhan::js::fetch
