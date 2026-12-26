#include <folly/CancellationToken.h>
#include <folly/OperationCancelled.h>
#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <gtest/gtest.h>

#include <array>
#include <format>
#include <mutex>
#include <stdexcept>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "FetchHTTPFixture.hpp"
#include "FetchScript.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"

namespace idhan::js::tests
{

TEST( DownloaderFetchBuffer, ReportsCancellationInsteadOfEndOfStream )
{
	auto body { std::make_shared< network::ResponseBody >() };
	body->finish();
	folly::CancellationSource cancellation;
	cancellation.requestCancellation();

	auto read { folly::coro::co_withCancellation( cancellation.getToken(), body->read() ) };
	EXPECT_THROW( folly::coro::blockingWait( std::move( read ) ), folly::OperationCancelled );
}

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

	void run( std::string_view body, downloader::ProgressObserver progress = {} )
	{
		folly::CPUThreadPoolExecutor pool { 2 };
		auto work { folly::getKeepAliveToken( pool ) };
		auto js { folly::SerialExecutor::create( work ) };
		auto runtime { requireJS( installBindings( std::make_shared< IDHANJSRuntime >( JSExecutors { js, work } ) ) ) };
		runtime->progress = std::move( progress );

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

TEST_F( DownloaderFetch, ReportsSeparateRequestLifecyclesFromOneParser )
{
	std::mutex mutex;
	std::vector< std::pair< std::string, Json::Value > > events;
	run(
		R"JS(
    await (await fetch(origin + "/small?token=fixture")).text();
    await (await fetch(origin + "/json")).text();
)JS",
		[ & ]( const std::string_view type, Json::Value data )
		{
			if ( !type.starts_with( "item.request." ) ) return;
			const std::lock_guard lock { mutex };
			events.emplace_back( type, std::move( data ) );
		} );

	const std::lock_guard lock { mutex };
	ASSERT_EQ( events.size(), 8 );
	for ( const auto offset : { 0u, 4u } )
	{
		const auto& [ started, request ] { events[ offset ] };
		const auto& [ transfering, transfer ] { events[ offset + 1 ] };
		const auto& [ responded, response ] { events[ offset + 2 ] };
		const auto& [ finished, result ] { events[ offset + 3 ] };
		EXPECT_EQ( started, "item.request.started" );
		EXPECT_EQ( transfering, "item.request.transfering" );
		EXPECT_EQ( responded, "item.request.responded" );
		EXPECT_EQ( finished, "item.request.finished" );
		EXPECT_EQ( request[ "method" ].asString(), "GET" );
		EXPECT_EQ( transfer[ "request_id" ], request[ "request_id" ] );
		EXPECT_EQ( response[ "request_id" ], request[ "request_id" ] );
		EXPECT_EQ( response[ "status" ], result[ "status" ] );
		EXPECT_EQ( result[ "request_id" ], request[ "request_id" ] );
		EXPECT_EQ( result[ "outcome" ].asString(), "completed" );
	}
	EXPECT_TRUE( events[ 0 ].second[ "url" ].asString().ends_with( "/small" ) );
	EXPECT_NE( events[ 0 ].second[ "request_id" ], events[ 4 ].second[ "request_id" ] );
}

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

TEST_F( DownloaderFetch, BuffersTheResponseBeforeTheParserReadsIt )
{
	run( R"JS(
    const response = await fetch(origin + "/large-buffered");
    const status = await fetch(origin + "/large-buffered-status");
    check(await status.text() === "sent", "The transfer stalled before the parser read it");
    const blob = await response.blob();
    check(blob.size === 64 * 1024 * 1024 + 1, "Large response was truncated");
    check(await blob.slice(0, 1).text() === "x", "Large response lost its buffered prefix");
    check(await blob.slice(-1).text() === "y", "Large response lost its final byte");
)JS" );
}

TEST_F( DownloaderFetch, WrapsTheCompleteResponseAsAnImportableFile )
{
	run( R"JS(
    const response = await fetch(origin + "/small");
    const blob = await response.blob();
    check(response.bodyUsed, "Reading a blob should consume the response");
    const file = await idhan.createFile(blob);
    check(file.writable === null || file.writable === undefined, "The downloaded file should already be complete");
    check(await file.finish().text() === "small response", "The importable file lost response data");
)JS" );
}

TEST_F( DownloaderFetch, DrainsQueuedBodiesInOrder )
{
	run( R"JS(
    const large = await fetch(origin + "/large");
    check((await fetch(origin + "/small")).ok, "Another transfer should progress while a body is unread");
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

TEST_F( DownloaderFetch, SendsMethodHeadersAndBody )
{
	run( R"JS(
    async function echo(init) {
        const response = await fetch(origin + "/echo", init);
        check(response.status === 200, `Echo returned ${response.status}`);
        return await response.text();
    }

    const json = await echo({method: "POST", headers: {"Content-Type": "application/json", "X-Test": " yes "}, body: '[{"a":"g"}]'});
    check(json === 'POST\napplication/json\nyes\n[{"a":"g"}]', `Bad JSON echo ${JSON.stringify(json)}`);

    const text = await echo({method: "put", body: "plain"});
    check(text === "PUT\ntext/plain;charset=UTF-8\n-\nplain", `Bad text echo ${JSON.stringify(text)}`);

    const bytes = new Uint8Array([120, 97, 98, 99, 121]).subarray(1, 4);
    const binary = await echo({method: "POST", headers: [["X-Test", "pairs"]], body: bytes});
    check(binary === "POST\n-\npairs\nabc", `Bad binary echo ${JSON.stringify(binary)}`);

    const headers = new Headers();
    headers.set("X-Test", "native");
    const buffer = await echo({method: "PATCH", headers, body: new Uint8Array([100, 101]).buffer});
    check(buffer === "PATCH\n-\nnative\nde", `Bad buffer echo ${JSON.stringify(buffer)}`);

    const form = await echo({method: "POST", body: new URLSearchParams({a: "1", b: "x y"})});
    check(form === "POST\napplication/x-www-form-urlencoded;charset=UTF-8\n-\na=1&b=x+y", `Bad form echo ${JSON.stringify(form)}`);

    const empty = await echo({method: "POST"});
    check(empty === "POST\n-\n-\n", `Bad empty echo ${JSON.stringify(empty)}`);

    const fetched = await echo(undefined);
    check(fetched === "GET\n-\n-\n", `Bad GET echo ${JSON.stringify(fetched)}`);

    const fields = [];
    const withGetters = await echo({
        get method() { fields.push("method"); return "POST"; },
        get headers() { fields.push("headers"); return {"X-Test": "getters"}; },
        get body() { fields.push("body"); return "ordered"; },
    });
    check(fields.join(",") === "method,headers,body", "Options should be read once in order");
    check(withGetters === "POST\ntext/plain;charset=UTF-8\ngetters\nordered", "Options were not applied");
)JS" );
}

TEST_F( DownloaderFetch, RejectsInvalidRequestOptions )
{
	run( R"JS(
    async function rejection(init) {
        const pending = fetch(origin + "/echo", init);
        check(pending instanceof Promise, "Invalid options should still return a Promise");
        try {
            await pending;
        } catch (error) {
            return error;
        }
        throw new Error(`Request ${JSON.stringify(init)} was not rejected`);
    }

    check((await rejection({body: "x"})) instanceof TypeError, "GET with a body should reject");
    check((await rejection({method: "HEAD", body: "x"})) instanceof TypeError, "HEAD with a body should reject");
    check((await rejection({method: "TRACE"})) instanceof TypeError, "TRACE should reject");
    check((await rejection({method: "BAD METHOD"})) instanceof TypeError, "Invalid methods should reject");
    check((await rejection({headers: {"X-Test": "a\r\nInjected: b"}})) instanceof TypeError, "Header injection should reject");
    check((await rejection({headers: {"Bad Name": "a"}})) instanceof TypeError, "Invalid header names should reject");
    check((await rejection({headers: [["X-Test"]]})) instanceof TypeError, "Incomplete header pairs should reject");

    const thrown = new Error("getter");
    let readBody = false;
    const getter = await rejection({
        method: "POST",
        get headers() { throw thrown; },
        get body() { readBody = true; },
    });
    check(getter === thrown, "Errors thrown while reading options should reject unchanged");
    check(!readBody, "Options after a failed getter should not be read");
)JS" );
}

} // namespace idhan::js::tests
