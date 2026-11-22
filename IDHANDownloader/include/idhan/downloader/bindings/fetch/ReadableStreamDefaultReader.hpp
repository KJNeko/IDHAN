#pragma once

#include <folly/coro/Task.h>

#include <deque>
#include <memory>

#include "idhan/downloader/bindings/promise/PendingPromise.hpp"
#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js::fetch
{

class ReadableStream;

class ReadableStreamDefaultReader : public std::enable_shared_from_this< ReadableStreamDefaultReader >
{
	enum class Operation
	{
		read,
		cancel,
		close_iterator
	};

	struct Request
	{
		Operation operation;
		PendingPromise promise;
	};

	std::shared_ptr< ReadableStream > m_stream;
	std::deque< Request > m_requests {};
	bool m_running {};
	bool m_iterator;

	void unlock() noexcept;
	JSValueHandle enqueue( const JSObject& receiver, Operation operation );

	static folly::coro::Task<> drain(
		std::shared_ptr< ReadableStreamDefaultReader > reader,
		std::weak_ptr< IDHANJSRuntime > runtime,
		folly::Executor::KeepAlive<> work );

  public:

	explicit ReadableStreamDefaultReader( std::shared_ptr< ReadableStream > stream, bool iterator );

	[[= Method( "read" )]] JSValueHandle read( const JSObject& receiver );
	[[= Method( "cancel" )]] JSValueHandle cancel( const JSObject& receiver );
	[[= Method( "releaseLock" )]] void releaseLock();

	JSValueHandle closeIterator( const JSObject& receiver );
};

} // namespace idhan::js::fetch
