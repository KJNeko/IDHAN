#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

#include "FetchScript.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "idhan/downloader/bindings/file/File.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::js::tests
{

class DownloaderFile : public ::testing::Test
{
  protected:

	static void SetUpTestSuite()
	{
		folly::SingletonVault::singleton()->registrationComplete();
		IOUring::init();
	}

	void run( std::string_view contents, std::string_view body )
	{
		std::unique_ptr< std::FILE, decltype( &std::fclose ) > temporary { std::tmpfile(), &std::fclose };
		ASSERT_TRUE( temporary );
		ASSERT_EQ( std::fwrite( contents.data(), 1, contents.size(), temporary.get() ), contents.size() );
		ASSERT_EQ( std::fflush( temporary.get() ), 0 );
		const int descriptor { dup( fileno( temporary.get() ) ) };
		ASSERT_GE( descriptor, 0 );
		auto file { std::make_shared< File >(
			FileIOUring { descriptor, contents.size() }, "sample.bin", "APPLICATION/OCTET-STREAM", 123 ) };
		temporary.reset();

		folly::CPUThreadPoolExecutor pool { 2 };
		auto work { folly::getKeepAliveToken( pool ) };
		auto js { folly::SerialExecutor::create( work ) };
		auto runtime { requireJS( installBindings( std::make_shared< IDHANJSRuntime >( JSExecutors { js, work } ) ) ) };
		auto global { requireJS( JSObject::global( runtime->sharedContext() ) ) };
		requireJS( global.setProperty(
			"sample", runtime->wrap( convertFromNative( runtime->context(), std::move( file ) ) ) ) );

		std::string script { R"JS(
(async () => {
    function check(condition, message) {
        if (!condition) throw new Error(message);
    }
    function expectTypeError(callback, message) {
        try {
            callback();
        } catch (error) {
            if (error instanceof TypeError) return;
            throw error;
        }
        throw new Error(message);
    }
)JS" };
		script += body;
		script += "\n})()";
		const auto outcome_e {
			folly::coro::blockingWait( folly::coro::co_withExecutor( js, awaitScript( runtime, script ) ) )
		};
		ASSERT_TRUE( outcome_e.has_value() ) << outcome_e.error();
	}
};

TEST_F( DownloaderFile, ExposesMetadataAndChecksReceivers )
{
	run( "hello", R"JS(
    check(sample instanceof File && sample instanceof Blob, "Wrong prototype");
    check(Object.getPrototypeOf(File) === Blob, "Wrong constructor inheritance");
    check(Object.getPrototypeOf(File.prototype) === Blob.prototype, "Wrong prototype inheritance");
    check(sample.size === 5 && sample.lastModified === 123, "Wrong numeric metadata");
    check(sample.name === "sample.bin" && sample.type === "application/octet-stream", "Wrong file metadata");
    expectTypeError(() => new File(["hello"], "sample.bin"), "File must be supplied by the host");
    expectTypeError(() => new Blob(["hello"]), "Blob must be supplied by the host");

    const forged = Object.create(File.prototype);
    const size = Object.getOwnPropertyDescriptor(Blob.prototype, "size").get;
    const name = Object.getOwnPropertyDescriptor(File.prototype, "name").get;
    const blob = sample.slice();
    check(size.call(sample) === 5 && size.call(blob) === 5, "Blob getter rejected a native receiver");
    expectTypeError(() => size.call(forged), "Blob getter accepted a forged receiver");
    expectTypeError(() => name.call(blob), "File getter accepted a Blob");
    for (const method of [Blob.prototype.slice, Blob.prototype.stream, Blob.prototype.text, Blob.prototype.arrayBuffer]) {
        expectTypeError(() => method.call(forged), "Blob method accepted a forged receiver");
    }
)JS" );
}

TEST_F( DownloaderFile, ReadsIndependentStreamsAndSlicesFromAnOwnedDescriptor )
{
	const std::string contents { std::string( 1024 * 1024, 'x' ) + "tail" };
	run( contents, R"JS(
    const reader = sample.stream().getReader();
    const full = sample.stream();
    const tail = Blob.prototype.slice.call(sample, -4, undefined, "TEXT/PLAIN");
    const boundary = sample.slice(1048574, -2);
    check(tail instanceof Blob && !(tail instanceof File), "Wrong slice prototype");
    check(tail.size === 4 && tail.type === "text/plain", "Wrong slice metadata");
    sample = undefined;

    const {value, done} = await reader.read();
    check(!done && value instanceof Uint8Array && value.length < 1048580, "Expected a bounded chunk");
    await reader.cancel();
    check((await reader.read()).done, "Cancelled stream did not close");
    reader.releaseLock();

    let total = 0;
    for await (const chunk of full) total += chunk.length;
    check(total === 1048580, "Independent stream lost bytes");
    check(await boundary.text() === "xxta", "Slice crossing the boundary returned the wrong bytes");
    check(await tail.text() === "tail", "Slice did not retain its backing file");
    check((await tail.slice(1, -1).text()) === "ai", "Nested slice used incorrect offsets");
    check((await tail.slice(3, 1).arrayBuffer()).byteLength === 0, "Reversed range was not empty");
    const bytes = new Uint8Array(await tail.arrayBuffer());
    check(bytes.length === 4 && bytes[0] === 116 && bytes[3] === 108, "ArrayBuffer has incorrect bytes");
)JS" );
}

TEST_F( DownloaderFile, CoercesSliceOffsetsAndNormalizesContentType )
{
	run( "abcdef", R"JS(
    const cases = [
        [undefined, undefined, "abcdef"],
        [-Infinity, Infinity, "abcdef"],
        [-20, -1, "abcde"],
        [1.9, -1.9, "bcde"],
        ["2", 4, "cd"],
        [NaN, 2, "ab"],
        [Infinity, undefined, ""],
        [4, 2, ""],
    ];
    for (const [start, end, expected] of cases) {
        const slice = sample.slice(start, end);
        check(slice.size === expected.length && await slice.text() === expected,
              `Unexpected slice for [${start}, ${end}]`);
        check(slice.type === "", "An omitted content type should produce an empty type");
    }
    check(sample.slice(0, 1, "TEXT/PLAIN").type === "text/plain", "Type was not lowercased");
    for (const type of ["text/\u0000plain", "text/\u00e9"]) {
        check(sample.slice(0, 1, type).type === "", "Invalid content type was retained");
    }

    const original = new Error("offset conversion");
    let caught;
    try { sample.slice({ valueOf() { throw original; } }); }
    catch (error) { caught = error; }
    check(caught === original, "Slice replaced the offset conversion error");
)JS" );
}

TEST_F( DownloaderFile, PreservesBinaryBytesAndDecodesUtf8Text )
{
	const std::string_view contents { "\xef\xbb\xbf" "A\0\xc3\xa9", 7 };
	run( contents, R"JS(
    const first = new Uint8Array(await sample.arrayBuffer());
    check(first.join(",") === "239,187,191,65,0,195,169", "ArrayBuffer changed the file bytes");
    first[3] = 90;
    const second = new Uint8Array(await sample.arrayBuffer());
    check(second[3] === 65, "Mutating one ArrayBuffer changed another read");
    check(await sample.text() === "A\u0000\u00e9", "Text did not decode UTF-8 and remove the BOM");
    check(await sample.slice(5).text() === "\u00e9", "Slice text used the wrong byte offset");
)JS" );
}

TEST_F( DownloaderFile, ReadsAnEmptyFile )
{
	run( "", R"JS(
    check(sample.size === 0, "Wrong empty file size");
    check(await sample.text() === "", "Empty file returned text");
    check((await sample.arrayBuffer()).byteLength === 0, "Empty file returned bytes");
    check(sample.slice(-1, Infinity).size === 0, "Empty file produced a nonempty slice");

    const reader = sample.stream().getReader();
    const { value, done } = await reader.read();
    check(done && value === undefined, "Empty stream yielded a chunk");
    check((await reader.read()).done, "Empty stream reopened after EOF");
    reader.releaseLock();
)JS" );
}

} // namespace idhan::js::tests
