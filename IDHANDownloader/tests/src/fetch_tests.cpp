#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <gtest/gtest.h>

#include <format>
#include <memory>
#include <string_view>

#include "FetchHTTPFixture.hpp"
#include "FetchScript.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"

namespace idhan::js::tests
{

class DownloaderFetch : public ::testing::Test
{
	FetchHTTPFixture m_http {};

  protected:

	void SetUp() override
	{
		static const bool initialized {
			[]
			{
				folly::SingletonVault::singleton()->registrationComplete();
				return true;
			}()
		};
		(void)initialized;
		network::ctx()->setHostLanes( FetchHTTPFixture::loopbackLanes( network::HostLanePolicy { .concurrency = 4 } ) );
	}

	void TearDown() override { network::deinit(); }

	void run( std::string_view body )
	{
		folly::CPUThreadPoolExecutor pool { 2 };
		auto work { folly::getKeepAliveToken( pool ) };
		auto js { folly::SerialExecutor::create( work ) };
		auto runtime { requireJS( installBindings( std::make_shared< IDHANJSRuntime >( JSExecutors { js, work } ) ) ) };

		const auto script { std::format(
			R"JS(
const origin = "{}";
const limit = {};
(async () => {{
    function check(condition, message) {{
        if (!condition) throw new Error(message);
    }}
{}
}})()
)JS",
			m_http.origin(),
			IDHAN_DOWNLOAD_BUFFER_BYTES,
			body ) };
		const auto outcome_e {
			folly::coro::blockingWait( folly::coro::co_withExecutor( js, awaitScript( runtime, script ) ) )
		};
		ASSERT_TRUE( outcome_e.has_value() ) << outcome_e.error();
	}
};

TEST_F( DownloaderFetch, ReadsSmallAndBoundaryBodies )
{
	run( R"JS(
    const pending = fetch(origin + "/small");
    let settled = false;
    pending.then(() => { settled = true; }, () => { settled = true; });
    await Promise.resolve();

    check(pending instanceof Promise, "fetch should return a Promise");
    check(!settled, "fetch settled before yielding to the event loop");

    const response = await pending;

    check(response instanceof Response, "fetch should return a Response");
    check(response.status === 200, `Expected status 200, received ${response.status}`);
    check(response.ok, "Response should be ok");
    check(response.url === origin + "/small", `Wrong response URL ${response.url}`);
    check(!response.bodyUsed, "Body marked used before it was read");

    const text = await response.text();

    check(response.bodyUsed, "Body not marked used after it was read");
    check(text === "small response", "Small response changed");

    let reused = false;
    try { await response.text(); }
    catch (error) { reused = error instanceof TypeError; }
    check(reused, "Reading a used body should reject with TypeError");

    const boundary = await fetch(origin + "/boundary");
    check((await boundary.text()) === "x".repeat(limit), "Response at the threshold changed");

    const json = await fetch(origin + "/json");
    check((await json.json()).ok && json.bodyUsed, "JSON should consume and parse the body");
)JS" );
}

TEST_F( DownloaderFetch, DrainsQueuedBodiesAndResumesPausedTransfers )
{
	run( R"JS(
    const large = await fetch(origin + "/large");
    check((await fetch(origin + "/small")).ok, "Another transfer should progress while a body is paused");
    const stream = large.body;
    check(stream instanceof ReadableStream && stream === large.body, "Missing response stream");
    const reader = stream.getReader();
    check(reader instanceof ReadableStreamDefaultReader, "Missing default reader");
    check(stream.locked && !large.bodyUsed, "Acquiring a reader should only lock the stream");
    let rejected = false;
    try { await large.text(); }
    catch (error) { rejected = error instanceof TypeError; }
    check(rejected && !large.bodyUsed, "Consuming a locked body should reject without using it");

    let offset = 0;
    function consume(chunk) {
        check(chunk instanceof Uint8Array, "Response chunk should be Uint8Array");
        for (const byte of chunk) {
            const expected = (offset * 31 ^ offset >> 8 ^ offset >> 16) & 255;
            if (byte !== expected) throw new Error(`Wrong response byte at ${offset}`);
            offset++;
        }
    }
    const first = reader.read();
    const second = reader.read();
    check(large.bodyUsed, "Calling read should mark the body used");
    for (const result of await Promise.all([first, second])) {
        check(!result.done, "The file ended early");
        check(result.value.byteLength <= limit, "A read exceeded the response queue limit");
        consume(result.value);
    }
    reader.releaseLock();
    for await (const chunk of stream) consume(chunk);
    check(offset === limit + 150000, `Wrong streamed body length: ${offset}`);
    check(!stream.locked, "Iteration should release the reader lock");
)JS" );
}

TEST_F( DownloaderFetch, CancelsResponseStream )
{
	run( R"JS(
    const cancelled = await fetch(origin + "/large");
    const cancelledReader = cancelled.body.getReader();
    const cancelledRead = cancelledReader.read();
    await cancelledReader.cancel();
    check((await cancelledRead).done && (await cancelledReader.read()).done, "Cancellation did not close the stream");
    cancelledReader.releaseLock();

    const iterated = await fetch(origin + "/large");
    for await (const chunk of iterated.body) {
        check(chunk instanceof Uint8Array, "Iterator should yield bytes");
        break;
    }
    check(!iterated.body.locked, "Ending iteration should unlock the stream");
    const remaining = iterated.body.getReader();
    check((await remaining.read()).done, "Ending iteration should cancel the stream");
    remaining.releaseLock();
)JS" );
}

TEST_F( DownloaderFetch, ResolvesHeadersBeforeBodyArrives )
{
	run( R"JS(
    const gated = await fetch(origin + "/gated");
    check(gated.headers.get("x-stream-test") === "yes", "Header unavailable before the body");
    const gatedBody = gated.arrayBuffer();
    await fetch(origin + "/release");
    const bytes = new Uint8Array(await gatedBody);
    check(bytes.length === 4 && bytes[0] === 108 && bytes[3] === 101, "Bad gated response");
)JS" );
}

} // namespace idhan::js::tests
