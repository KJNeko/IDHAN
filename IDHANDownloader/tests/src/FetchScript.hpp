#pragma once

#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSPromise.hpp"

namespace idhan::js::tests
{

inline folly::coro::Task< std::expected< void, std::string > > awaitScript(
	std::shared_ptr< IDHANJSRuntime > runtime,
	std::string_view source )
{
	runtime->enter();
	auto result { runtime->wrap(
		JS_Eval( runtime->context(), source.data(), source.size(), "<fetch-test>", JS_EVAL_TYPE_GLOBAL ) ) };

	if ( result.isException() )
	{
		co_return std::unexpected { JSException::take( runtime->sharedContext() ).describe() };
	}

	auto promise_e { JSPromise::fromValue( std::move( result ) ) };

	if ( !promise_e.has_value() ) co_return std::unexpected { promise_e.error().describe() };

	auto& promise { *promise_e };
	runtime->drainJobs();
	co_await runtime->waitIdle();
	runtime->enter();

	std::expected< void, std::string > outcome {};
	const auto state { promise.state() };

	if ( state == JS_PROMISE_PENDING )
	{
		outcome = std::unexpected { std::string { "Script is still awaiting a promise, but no jobs remain" } };
	}

	if ( state == JS_PROMISE_REJECTED )
	{
		const auto reason { promise.settledValue() };
		outcome = std::unexpected { reason->toString().value_or( "Failed to format JavaScript error" ) };
	}

	co_await runtime->shutdown();
	runtime->enter();
	co_return outcome;
}

} // namespace idhan::js::tests
