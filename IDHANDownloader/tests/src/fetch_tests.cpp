#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <gtest/gtest.h>

#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"
#include "idhan/downloader/handles/JSPromise.hpp"

namespace idhan::js::tests
{

static folly::coro::Task< std::expected< void, std::string > > awaitScript(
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

TEST( DownloaderFetch, FetchesExampleDomain )
{
	folly::SingletonVault::singleton()->registrationComplete();
	folly::CPUThreadPoolExecutor pool { 2 };
	auto work { folly::getKeepAliveToken( pool ) };
	auto js { folly::SerialExecutor::create( work ) };
	auto runtime { requireJS( installBindings( std::make_shared< IDHANJSRuntime >( JSExecutors { js, work } ) ) ) };

	const auto outcome_e { folly::coro::blockingWait(
		folly::coro::co_withExecutor(
			js,
			awaitScript(
				runtime,
				R"JS(
        (async () => {
            function check(condition, message) {
                if (!condition) throw new Error(message);
            }

            const pending = fetch("https://example.com/");
            let settled = false;
            pending.then(() => { settled = true; }, () => { settled = true; });
            await Promise.resolve();

            check(pending instanceof Promise, "fetch should return a Promise");
            check(!settled, "fetch settled before yielding to the event loop");

            const response = await pending;

            check(response.status === 200, `Expected status 200, received ${response.status}`);
            check(response.ok, "Response should be ok");
            check(response.url === "https://example.com/", `Wrong response URL ${response.url}`);
            check(!response.bodyUsed, "Body marked used before it was read");

            const text = await response.text();

            check(response.bodyUsed, "Body not marked used after it was read");
            check(text.includes("<title>Example Domain</title>"), "Body is not the example.com page");

            let reused = false;
            try { await response.text(); }
            catch (error) { reused = error instanceof TypeError; }
            check(reused, "Reading a used body should reject with TypeError");
        })()
    )JS" ) ) ) };

	ASSERT_TRUE( outcome_e.has_value() ) << outcome_e.error();
}

} // namespace idhan::js::tests
