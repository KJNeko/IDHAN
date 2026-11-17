#include <gtest/gtest.h>

#include <memory>
#include <string_view>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/JSReturn.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"

namespace idhan::downloader::tests
{

void checkBindingScript( std::string_view script )
{
	auto runtime = std::make_shared< IDHANJSRuntime >();
	idhan::js::installBindings( runtime );

	JSReturn result {
		runtime, JS_Eval( runtime->context(), script.data(), script.size(), "<binding-test>", JS_EVAL_TYPE_GLOBAL )
	};

	if ( result.isException() )
	{
		JSReturn error { runtime, JS_GetException( runtime->context() ) };

		FAIL() << error.toString();
	}
}

TEST( DownloaderBindings, ConstructorAndMethods )
{
	checkBindingScript( R"JS(
        function check(condition, message) {
            if (!condition) throw new Error(message);
        }

        const first = new Headers();
        const second = new Headers();

        check(first instanceof Headers, "Wrong prototype");
        check(first.get === second.get, "Methods should be shared");

        check(
            first.set("name", "value") === undefined,
            "Void return should become undefined"
        );

        check(first.get("name") === "value", "String round trip failed");

        first.set("name", "updated");
        check(first.get("name") === "updated", "Overwrite failed");

        second.set("name", "separate");
        check(first.get("name") === "updated", "Instances share native data");
        check(second.get("name") === "separate", "Second instance failed");

        first.set("binary", "a\u0000b");
        check(first.get("binary") === "a\u0000b", "Embedded NUL was lost");
    )JS" );
}

TEST( DownloaderBindings, RejectsMissingArguments )
{
	checkBindingScript( R"JS(
        const headers = new Headers();

        function expectTypeError(callback) {
            try {
                callback();
            } catch (error) {
                if (error instanceof TypeError) return;
                throw error;
            }

            throw new Error("Expected TypeError");
        }

        expectTypeError(() => headers.get());
        expectTypeError(() => headers.set());
        expectTypeError(() => headers.set("name"));
    )JS" );
}

TEST( DownloaderBindings, PreservesOriginalConversionException )
{
	checkBindingScript( R"JS(
        const headers = new Headers();
        const original = new Error("Cannot convert this header name");
        const originalStack = original.stack;

        const badName = {
            toString() {
                throw original;
            }
        };

        let caught = false;

        try {
            headers.set(badName, "value");
        } catch (error) {
            caught = true;

            if (error !== original) {
                throw new Error("Original exception was replaced");
            }

            if (error.stack !== originalStack) {
                throw new Error("Original stack was changed");
            }
        }

        if (!caught) {
            throw new Error("Conversion exception was swallowed");
        }

        // The context should remain usable after the handled failure.
        headers.set("name", "value");

        if (headers.get("name") !== "value") {
            throw new Error("Binding failed after conversion exception");
        }
    )JS" );
}

} // namespace idhan::downloader::tests