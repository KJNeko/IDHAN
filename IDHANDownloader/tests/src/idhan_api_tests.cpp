#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "FetchScript.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"

namespace idhan::js::tests
{

static folly::coro::Task< UrlLookupState > lookupUrl( std::string url )
{
	if ( url == "https://example.test/file.jpg" ) co_return UrlLookupState { UrlKind::direct, true, true, true };

	if ( url == "https://example.test/missing.jpg" ) co_return UrlLookupState { UrlKind::direct, true, false, true };

	if ( url == "https://example.test/post/1" ) co_return UrlLookupState { UrlKind::post, true, false };

	if ( url == "https://example.test/unclassified" ) co_return UrlLookupState { UrlKind::unknown, true, false };

	co_return UrlLookupState {};
}

TEST( DownloaderIDHANApi, ParsesOnlyAbsoluteHttpUrls )
{
	folly::SingletonVault::singleton()->registrationComplete();
	folly::CPUThreadPoolExecutor pool { 2 };
	auto work { folly::getKeepAliveToken( pool ) };
	auto js { folly::SerialExecutor::create( work ) };
	auto runtime { requireJS( installBindings( std::make_shared< IDHANJSRuntime >( JSExecutors { js, work } ) ) ) };

	constexpr auto script { R"JS(
(async () => {
    if (idhan.parseHttpUrl("HTTPS://Example.TEST:443/a/../post/1") !== "https://example.test/post/1" ||
        idhan.parseHttpUrl("http://example.test") !== "http://example.test/") {
        throw new Error("Expected a normalized HTTP(S) URL");
    }
    for (const url of ["", "/post/1", "https://", "mailto:person@example.test", "ftp://example.test/file"]) {
        if (idhan.parseHttpUrl(url) !== null) throw new Error("Expected an unusable URL to return null");
    }
})()
)JS" };
	const auto outcome_e {
		folly::coro::blockingWait( folly::coro::co_withExecutor( js, awaitScript( runtime, script ) ) )
	};
	ASSERT_TRUE( outcome_e.has_value() ) << outcome_e.error();
}

TEST( DownloaderIDHANApi, ResolvesUrlStateThroughTheNativeLookup )
{
	folly::SingletonVault::singleton()->registrationComplete();
	folly::CPUThreadPoolExecutor pool { 2 };
	auto work { folly::getKeepAliveToken( pool ) };
	auto js { folly::SerialExecutor::create( work ) };
	auto runtime {
		requireJS( installBindings( std::make_shared< IDHANJSRuntime >( JSExecutors { js, work } ), lookupUrl ) )
	};

	constexpr auto script { R"JS(
(async () => {
    function checkState(state, type, seen, imported, previouslyImported = false) {
        if (state.type !== type || state.seen !== seen || state.imported !== imported ||
            state.previouslyImported !== previouslyImported) {
            throw new Error("Unexpected URL state");
        }
    }
    const file = new URL("https://example.test/file.jpg");
    checkState(await idhan.fetchUrlState(file), "direct", true, true, true);
    checkState(await idhan.fetchUrlState("https://example.test/missing.jpg"), "direct", true, false, true);
    checkState(await idhan.fetchUrlState("https://example.test/post/1"), "post", true, false);
    checkState(await idhan.fetchUrlState("https://example.test/unclassified"), "unknown", true, false);
    checkState(await idhan.fetchUrlState("https://example.test/unseen"), "unknown", false, false);
    if (typeof idhan.createFile !== "function") throw new Error("File creation was not installed");

    try {
        await idhan.fetchUrlState("relative");
    } catch (error) {
        if (error instanceof TypeError) return;
        throw error;
    }
    throw new Error("Relative URL unexpectedly accepted");
})()
)JS" };
	const auto outcome_e {
		folly::coro::blockingWait( folly::coro::co_withExecutor( js, awaitScript( runtime, script ) ) )
	};
	ASSERT_TRUE( outcome_e.has_value() ) << outcome_e.error();
}

} // namespace idhan::js::tests
