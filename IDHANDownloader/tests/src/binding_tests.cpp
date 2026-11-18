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

TEST( DownloaderBindings, SearchParamsReflectedIteratorSetup )
{
	checkBindingScript( R"JS(
        function check(condition, message) {
            if (!condition) throw new Error(message);
        }

        const params = new URLSearchParams([["a", "1"], ["b", "2"]]);
        check(params.constructor === URLSearchParams, "Constructor was not linked");
        check(URLSearchParams.length === 0, "Wrong constructor arity");
        check(params.forEach.length === 1, "Wrong callback arity");
        check(params.keys.length === 0 && params.values.length === 0 &&
              params.entries.length === 0, "Wrong iterator factory arity");
        check(params[Symbol.iterator] === params.entries, "Iterator must alias entries");
        const alias = Object.getOwnPropertyDescriptor(URLSearchParams.prototype, Symbol.iterator);
        check(alias.writable && !alias.enumerable && alias.configurable,
              "Iterator alias flags changed");
        const tag = Object.getOwnPropertyDescriptor(URLSearchParams.prototype, Symbol.toStringTag);
        check(!tag.writable && !tag.enumerable && tag.configurable,
              "Type tag flags changed");

        const iterator = params.entries();
        const proto = Object.getPrototypeOf(iterator);
        const intrinsic = Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]()));
        check(Object.getPrototypeOf(proto) === intrinsic, "Wrong iterator inheritance");
        check(iterator[Symbol.iterator]() === iterator, "Iterator must return itself");
        check(iterator.next.length === 0, "Wrong next arity");
        check(Object.prototype.toString.call(iterator) === "[object URLSearchParams Iterator]",
              "Wrong iterator tag");

        const descriptor = Object.getOwnPropertyDescriptor(proto, "next");
        check(descriptor.writable && descriptor.enumerable && descriptor.configurable,
              "Iterator method flags changed");
        check(JSON.stringify([...iterator]) === '[["a","1"],["b","2"]]',
              "Entries failed");
        check(iterator.next().done, "Iterator should stay exhausted");
        check([...params.keys()].join() === "a,b", "Keys failed");
        check([...params.values()].join() === "1,2", "Values failed");

        const receiver = {};
        const visited = [];
        params.forEach(function(value, name, owner) {
            check(this === receiver && owner === params, "Callback receiver or owner changed");
            visited.push(name + value);
        }, receiver);
        check(visited.join() === "a1,b2", "forEach failed");

        for (const method of [params.forEach, params.keys, params.values, params.entries, iterator.next]) {
            let rejected = false;
            try { method.call({}); }
            catch (error) { rejected = error instanceof TypeError; }
            check(rejected, "Invalid receiver should throw TypeError");
        }

        const url = new URL("https://example.com/?a=1");
        check(url.searchParams === url.searchParams, "searchParams identity changed");
        url.searchParams.append("b", "2");
        check(url.search === "?a=1&b=2", "searchParams getter lost URL linkage");
        const href = Object.getOwnPropertyDescriptor(URL.prototype, "href");
        check(typeof href.get === "function" && typeof href.set === "function",
              "Installing an accessor removed its counterpart");
        url.href = "https://example.com/next?c=3";
        check(url.href === "https://example.com/next?c=3" && url.searchParams.get("c") === "3",
              "Reflected getter and setter failed");
    )JS" );
}

} // namespace idhan::downloader::tests
