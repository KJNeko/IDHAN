#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"

namespace idhan::downloader::tests
{

// Focused binding tests for https://url.spec.whatwg.org/#api.
// These are independent tests, not a vendored copy of the WPT conformance suite.
struct URLFeatureCase
{
	const char* name;
	const char* script;
};

class DownloaderURLFeatures : public testing::TestWithParam< URLFeatureCase >
{};

TEST_P( DownloaderURLFeatures, ImplementsStandardBehavior )
{
	const auto& test { GetParam() };
	SCOPED_TRACE( test.script );

	auto runtime { std::make_shared< idhan::js::IDHANJSRuntime >() };
	idhan::js::requireJS( idhan::js::installBindings( runtime ) );

	std::string script { R"JS(
        "use strict";

        function equal(actual, expected, label = "value") {
            if (!Object.is(actual, expected)) {
                throw new Error(`${label}: expected ${JSON.stringify(expected)}, got ${JSON.stringify(actual)}`);
            }
        }

        function arrayEqual(actual, expected) {
            equal(JSON.stringify(actual), JSON.stringify(expected));
        }

        function throwsTypeError(callback) {
            try {
                callback();
            } catch (error) {
                if (error instanceof TypeError) return;
                throw error;
            }
            throw new Error("Expected TypeError");
        }
    )JS" };
	script += test.script;

	idhan::js::JSValueHandle result {
		runtime, JS_Eval( runtime->context(), script.data(), script.size(), "<url-feature-test>", JS_EVAL_TYPE_GLOBAL )
	};

	if ( result.isException() )
	{
		idhan::js::JSValueHandle error { runtime, JS_GetException( runtime->context() ) };
		FAIL() << error.toString().value_or( "Failed to format JavaScript error" );
	}
}

INSTANTIATE_TEST_SUITE_P(
	URL,
	DownloaderURLFeatures,
	testing::Values(
		URLFeatureCase { "PatternDictionaryCaptures", R"JS(
            const pattern = new URLPattern({pathname: "/posts/:id", username: "", password: ""});
            const url = "https://example.com/posts/123?q=tag#section";
            const match = pattern.exec(url);
            equal(match.pathname.input, "/posts/123");
            equal(match.pathname.groups.id, "123");
            equal(match.search.input, "q=tag");
            equal(match.hash.input, "section");
            arrayEqual(match.inputs, [url]);
            equal(pattern.pathname, "/posts/:id");
            equal(pattern.test({pathname: "/posts/123"}), true);
            equal(pattern.exec("https://example.com/posts/123/extra"), null);
            throwsTypeError(() => pattern.exec({pathname: "/posts/123"}, "https://example.com/"));
        )JS" },
		URLFeatureCase { "PatternStringWithBaseAndOptions", R"JS(
            const base = "https://example.com/";
            const pattern = new URLPattern("/posts/:id", base, {ignoreCase: true});
            const match = pattern.exec("/POSTS/123", base);
            equal(match.hostname.input, "example.com");
            equal(match.pathname.groups.id, "123");
            arrayEqual(match.inputs, ["/POSTS/123", base]);
            equal(pattern.test("/POSTS/123", base), true);
        )JS" },
		URLFeatureCase { "ComponentGetters", R"JS(
            const url = new URL("https://user:pass@EXAMPLE.COM:8080/path?q=1#part");
            const expected = {
                href: "https://user:pass@example.com:8080/path?q=1#part",
                origin: "https://example.com:8080", protocol: "https:",
                username: "user", password: "pass", host: "example.com:8080",
                hostname: "example.com", port: "8080", pathname: "/path",
                search: "?q=1", hash: "#part"
            };
            for (const [name, value] of Object.entries(expected)) {
                equal(url[name], value, name);
            }
        )JS" },
		URLFeatureCase { "EmptyComponents", R"JS(
            const url = new URL("https://example.com");
            for (const name of ["username", "password", "port", "search", "hash"]) {
                equal(url[name], "", name);
            }
            equal(url.pathname, "/");
            equal(url.href, "https://example.com/");
        )JS" },
		URLFeatureCase { "Serialization", R"JS(
            const url = new URL("https://EXAMPLE.COM:443/a/../path?q=1#part");
            equal(url.toString(), url.href);
            equal(String(url), url.href);
            equal(url.toJSON(), url.href);
            equal(JSON.stringify(url), JSON.stringify(url.href));
            const snapshot = url.toString();
            url.pathname = "/changed";
            equal(snapshot, "https://example.com/path?q=1#part");
            equal(url.toString(), "https://example.com/changed?q=1#part");
        )JS" },
		URLFeatureCase { "HrefSetter", R"JS(
            const url = new URL("https://user:pass@example.com:8080/old?q=1#old");
            url.href = "http://OTHER.EXAMPLE:80/new?x=2#new";
            equal(url.href, "http://other.example/new?x=2#new");
            equal(url.origin, "http://other.example");
            equal(url.username, "");
            equal(url.password, "");
            equal(url.port, "");
        )JS" },
		URLFeatureCase { "InvalidHrefSetter", R"JS(
            const url = new URL("https://example.com/path");
            throwsTypeError(() => { url.href = "not an absolute URL"; });
            equal(url.href, "https://example.com/path");
        )JS" },
		URLFeatureCase { "ProtocolSetter", R"JS(
            const url = new URL("http://example.com:443/path");
            url.protocol = "https";
            equal(url.protocol, "https:");
            equal(url.href, "https://example.com/path");
            equal(url.port, "");
        )JS" },
		URLFeatureCase { "CredentialSetters", R"JS(
            const url = new URL("https://example.com/");
            url.username = "a b";
            url.password = "p@ss";
            equal(url.username, "a%20b");
            equal(url.password, "p%40ss");
            equal(url.href, "https://a%20b:p%40ss@example.com/");
            equal(url.origin, "https://example.com");
            url.username = "";
            url.password = "";
            equal(url.href, "https://example.com/");
        )JS" },
		URLFeatureCase { "HostSetter", R"JS(
            const url = new URL("https://example.com/path");
            url.host = "OTHER.EXAMPLE:8443";
            equal(url.hostname, "other.example");
            equal(url.port, "8443");
            equal(url.href, "https://other.example:8443/path");
            equal(url.origin, "https://other.example:8443");
        )JS" },
		URLFeatureCase { "HostnameSetter", R"JS(
            const url = new URL("https://example.com:8443/path");
            url.hostname = "OTHER.EXAMPLE";
            equal(url.host, "other.example:8443");
            equal(url.href, "https://other.example:8443/path");
        )JS" },
		URLFeatureCase { "PortSetter", R"JS(
            const url = new URL("https://example.com/");
            url.port = "8443";
            equal(url.port, "8443");
            equal(url.host, "example.com:8443");
            url.port = "443";
            equal(url.port, "");
            equal(url.href, "https://example.com/");
            url.port = "8080";
            url.port = "";
            equal(url.href, "https://example.com/");
        )JS" },
		URLFeatureCase { "PathnameSetter", R"JS(
            const url = new URL("https://example.com/old?q=1#part");
            url.pathname = "a b/../image name.png";
            equal(url.pathname, "/image%20name.png");
            equal(url.href, "https://example.com/image%20name.png?q=1#part");
        )JS" },
		URLFeatureCase { "SearchSetter", R"JS(
            const url = new URL("https://example.com/path#part");
            url.search = "q=hello world";
            equal(url.search, "?q=hello%20world");
            equal(url.href, "https://example.com/path?q=hello%20world#part");
            url.search = "";
            equal(url.href, "https://example.com/path#part");
            url.search = "?";
            equal(url.search, "");
            equal(url.href, "https://example.com/path?#part");
        )JS" },
		URLFeatureCase { "HashSetter", R"JS(
            const url = new URL("https://example.com/path?q=1");
            url.hash = "hello world";
            equal(url.hash, "#hello%20world");
            equal(url.href, "https://example.com/path?q=1#hello%20world");
            url.hash = "";
            equal(url.href, "https://example.com/path?q=1");
            url.hash = "#";
            equal(url.hash, "");
            equal(url.href, "https://example.com/path?q=1#");
        )JS" },
		URLFeatureCase { "InvalidComponentSettersAreIgnored", R"JS(
            const url = new URL("https://example.com:8443/path");
            const original = url.href;
            url.protocol = "1invalid:";
            equal(url.href, original);
            url.hostname = "bad host";
            equal(url.href, original);
            url.port = "65536";
            equal(url.href, original);
            url.port = "invalid";
            equal(url.href, original);
        )JS" },
		URLFeatureCase { "OriginIsReadOnly", R"JS(
            const url = new URL("https://example.com/");
            throwsTypeError(() => { url.origin = "https://other.example"; });
            equal(url.origin, "https://example.com");
        )JS" },
		URLFeatureCase { "OpaqueAndBlobOrigins", R"JS(
            const url = new URL("mailto:user@example.com");
            equal(url.origin, "null");
            equal(url.protocol, "mailto:");
            equal(url.host, "");
            equal(url.pathname, "user@example.com");
            equal(new URL("data:text/plain,hello").origin, "null");
            equal(new URL("blob:https://example.com/id").origin, "https://example.com");
        )JS" },
		URLFeatureCase { "UnicodeAndIPHosts", R"JS(
            equal(new URL("https://b\u00fccher.example/").hostname, "xn--bcher-kva.example");
            const ipv6 = new URL("http://[2001:0db8::1]:8080/");
            equal(ipv6.hostname, "[2001:db8::1]");
            equal(ipv6.host, "[2001:db8::1]:8080");
            equal(ipv6.origin, "http://[2001:db8::1]:8080");
            equal(new URL("http://127.1/").hostname, "127.0.0.1");
        )JS" },
		URLFeatureCase { "FileURL", R"JS(
            const url = new URL("../image.png", "file:///archive/gallery/page");
            equal(url.href, "file:///archive/image.png");
            equal(url.protocol, "file:");
            equal(url.hostname, "");
            equal(url.pathname, "/archive/image.png");
        )JS" },
		URLFeatureCase { "ConstructorValidation", R"JS(
            throwsTypeError(() => new URL());
            throwsTypeError(() => URL("https://example.com/"));
            for (const input of ["", "../relative", "https://", "https://[::1", "https://example.com:65536/"]) {
                throwsTypeError(() => new URL(input));
            }
        )JS" },
		URLFeatureCase { "ConstructorStringCoercion", R"JS(
            const input = { toString() { return "../image.png"; } };
            const base = { toString() { return "https://example.com/gallery/page"; } };
            equal(new URL(input, base).href, "https://example.com/image.png");
            equal(new URL(new URL("https://example.com/")).href, "https://example.com/");
            equal(new URL("image.png", new URL("https://example.com/gallery/")).href,
                  "https://example.com/gallery/image.png");
            equal(new URL("https://example.com/", undefined).href, "https://example.com/");
            equal(new URL(null, "https://example.com/").pathname, "/null");
            throwsTypeError(() => new URL(Symbol("url")));
        )JS" },
		URLFeatureCase { "ConstructorConvertsArgumentsOnceInOrder", R"JS(
            const calls = [];
            const input = { toString() { calls.push("input"); return "../image.png"; } };
            const base = { toString() { calls.push("base"); return "https://example.com/gallery/page"; } };
            equal(new URL(input, base).href, "https://example.com/image.png");
            arrayEqual(calls, ["input", "base"]);
        )JS" },
		URLFeatureCase { "ConstructorDoesNotConvertIgnoredArguments", R"JS(
            const extra = { toString() { throw new Error("Must not convert an ignored argument"); } };
            equal(new URL("https://example.com/", undefined, extra).href, "https://example.com/");
        )JS" },
		URLFeatureCase { "PreservesConversionExceptions", R"JS(
            const original = new Error("URL conversion failed");
            const bad = { toString() { throw original; } };
            let caught = false;
            try { new URL(bad); } catch (error) {
                caught = true;
                equal(error, original);
            }
            equal(caught, true);
            const url = new URL("https://example.com/");
            caught = false;
            try { url.pathname = bad; } catch (error) {
                caught = true;
                equal(error, original);
            }
            equal(caught, true);
            equal(url.href, "https://example.com/");
        )JS" },
		URLFeatureCase { "StaticCanParse", R"JS(
            equal(URL.canParse("https://example.com/"), true);
            equal(URL.canParse("../image", "https://example.com/gallery/"), true);
            equal(URL.canParse("../image"), false);
            equal(URL.canParse("https://"), false);
            equal(URL.canParse("https://example.com/", "bad base"), false);
            equal(URL.canParse("https://example.com/", undefined), true);
            throwsTypeError(() => URL.canParse());
            throwsTypeError(() => URL.canParse(Symbol("url")));
        )JS" },
		URLFeatureCase { "StaticParse", R"JS(
            const url = URL.parse("../image", "https://example.com/gallery/page");
            equal(url instanceof URL, true);
            equal(url.href, "https://example.com/image");
            equal(URL.parse("https://"), null);
            equal(URL.parse("../image"), null);
            equal(URL.parse("https://example.com/", "bad base"), null);
            equal(URL.parse("https://example.com/", undefined).href, "https://example.com/");
            throwsTypeError(() => URL.parse());
            throwsTypeError(() => URL.parse(Symbol("url")));
        )JS" },
		URLFeatureCase { "InterfaceShape", R"JS(
            equal(URL.length, 1);
            equal(URL.prototype.constructor, URL);
            equal(URL.prototype.toString.length, 0);
            equal(URL.prototype.toJSON.length, 0);
            equal(URL.canParse.length, 1);
            equal(URL.parse.length, 1);
            equal(Object.prototype.toString.call(new URL("https://example.com/")), "[object URL]");
            for (const name of ["href", "origin", "protocol", "username", "password",
                                "host", "hostname", "port", "pathname", "search", "searchParams", "hash"]) {
                const descriptor = Object.getOwnPropertyDescriptor(URL.prototype, name);
                equal(typeof descriptor.get, "function", name);
                equal(typeof descriptor.set,
                      name === "origin" || name === "searchParams" ? "undefined" : "function", name);
                equal(descriptor.enumerable, true, name);
                equal(descriptor.configurable, true, name);
            }
        )JS" },
		URLFeatureCase { "SubclassingAndInstanceIsolation", R"JS(
            class DerivedURL extends URL {}
            const first = new DerivedURL("https://example.com/?a=1");
            const second = new URL("https://example.com/?a=1");
            equal(first instanceof DerivedURL, true);
            equal(first instanceof URL, true);
            equal(Object.getPrototypeOf(first), DerivedURL.prototype);
            equal(first.toString, second.toString);
            first.pathname = "/changed";
            first.searchParams.set("a", "2");
            equal(first.href, "https://example.com/changed?a=2");
            equal(second.href, "https://example.com/?a=1");
        )JS" },
		URLFeatureCase { "ExtraArgumentsAreIgnored", R"JS(
            equal(new URL("image", "https://example.com/", 123).href, "https://example.com/image");
            equal(URL.canParse("image", "https://example.com/", 123), true);
            equal(URL.parse("image", "https://example.com/", 123).href, "https://example.com/image");
        )JS" },
		URLFeatureCase { "MethodsValidateReceiver", R"JS(
            throwsTypeError(() => URL.prototype.toString.call({}));
            throwsTypeError(() => URL.prototype.toJSON.call({}));
            const href = Object.getOwnPropertyDescriptor(URL.prototype, "href");
            equal(typeof href.get, "function");
            equal(typeof href.set, "function");
            throwsTypeError(() => href.get.call({}));
            throwsTypeError(() => href.set.call({}, "https://example.com/"));
        )JS" },
		URLFeatureCase { "SearchParamsIdentityAndReadOnlyReference", R"JS(
            const url = new URL("https://example.com/?a=1");
            const params = url.searchParams;
            equal(params instanceof URLSearchParams, true);
            equal(url.searchParams, params);
            throwsTypeError(() => { url.searchParams = new URLSearchParams(); });
            equal(url.searchParams, params);
            params.append("b", "2");
            equal(url.search, "?a=1&b=2");
            equal(url.href, "https://example.com/?a=1&b=2");
        )JS" },
		URLFeatureCase { "SearchAndHrefUpdateExistingSearchParams", R"JS(
            const url = new URL("https://example.com/?a=1");
            const params = url.searchParams;
            url.search = "?b=2&b=3";
            equal(url.searchParams, params);
            equal(params.get("a"), null);
            arrayEqual(params.getAll("b"), ["2", "3"]);
            url.href = "https://other.example/path?c=4";
            equal(url.searchParams, params);
            equal(params.get("b"), null);
            equal(params.get("c"), "4");
            params.set("c", "5");
            equal(url.href, "https://other.example/path?c=5");
        )JS" },
		URLFeatureCase { "SearchParamsOutlivesURLWrapper", R"JS(
            const params = (() => new URL("https://example.com/?a=1").searchParams)();
            equal(params.get("a"), "1");
            params.set("a", "2");
            equal(params.get("a"), "2");
        )JS" },
		URLFeatureCase { "SearchParamsReserializesQuery", R"JS(
            const url = new URL("https://example.com/?q=hello%20~#part");
            equal(url.searchParams.get("q"), "hello ~");
            url.searchParams.sort();
            equal(url.search, "?q=hello+%7E");
            url.searchParams.delete("q");
            equal(url.search, "");
            equal(url.href, "https://example.com/#part");
        )JS" } ),
	[]( const testing::TestParamInfo< URLFeatureCase >& info ) { return info.param.name; } );

INSTANTIATE_TEST_SUITE_P(
	URLSearchParams,
	DownloaderURLFeatures,
	testing::Values(
		URLFeatureCase { "Constructors", R"JS(
            equal(new URLSearchParams().toString(), "");
            equal(new URLSearchParams("?q=hello+world&x=%2B").get("q"), "hello world");
            equal(new URLSearchParams("x=%2B").get("x"), "+");
            equal(new URLSearchParams([["a", "1"], ["a", "2"]]).toString(), "a=1&a=2");
            equal(new URLSearchParams({ a: "1", b: "two words" }).toString(), "a=1&b=two+words");
            const original = new URLSearchParams("a=1");
            const copy = new URLSearchParams(original);
            copy.set("a", "2");
            equal(original.get("a"), "1");
            equal(copy.get("a"), "2");
            throwsTypeError(() => new URLSearchParams([["a"]]));
            throwsTypeError(() => new URLSearchParams([["a", "b", "c"]]));
        )JS" },
		URLFeatureCase { "RecordConvertsEachValueBeforeReadingTheNext", R"JS(
            const record = {
                a: { toString() { record.b = "updated"; return "1"; } },
                b: "original",
            };
            equal(new URLSearchParams(record).toString(), "a=1&b=updated");
        )JS" },
		URLFeatureCase { "AppendGetGetAllAndSize", R"JS(
            const params = new URLSearchParams();
            equal(params.append("a", "1"), undefined);
            params.append("a", "2");
            params.append("empty", "");
            equal(params.size, 3);
            equal(params.get("a"), "1");
            arrayEqual(params.getAll("a"), ["1", "2"]);
            equal(params.get("empty"), "");
            equal(params.get("missing"), null);
            arrayEqual(params.getAll("missing"), []);
            throwsTypeError(() => { params.size = 0; });
        )JS" },
		URLFeatureCase { "HasAndDeleteWithOptionalValue", R"JS(
            const params = new URLSearchParams("a=1&a=2&a=1&b=3");
            equal(params.has("a"), true);
            equal(params.has("a", "2"), true);
            equal(params.has("a", "3"), false);
            equal(params.has("missing"), false);
            equal(params.delete("a", "1"), undefined);
            equal(params.toString(), "a=2&b=3");
            params.delete("a");
            equal(params.toString(), "b=3");
            params.delete("missing");
            equal(params.size, 1);
        )JS" },
		URLFeatureCase { "SetReplacesDuplicatesInPlace", R"JS(
            const params = new URLSearchParams("a=1&b=2&a=3");
            equal(params.set("a", "4"), undefined);
            equal(params.toString(), "a=4&b=2");
            equal(params.size, 2);
            params.set("c", "5");
            equal(params.toString(), "a=4&b=2&c=5");
        )JS" },
		URLFeatureCase { "StableSortByUTF16CodeUnits", R"JS(
            const params = new URLSearchParams([["b", "1"], ["a", "2"], ["a", "3"]]);
            equal(params.sort(), undefined);
            equal(params.toString(), "a=2&a=3&b=1");
            const unicode = new URLSearchParams([["\uE000", "bmp"], ["\uD800\uDC00", "supplementary"]]);
            unicode.sort();
            arrayEqual(Array.from(unicode.values()), ["supplementary", "bmp"]);
        )JS" },
		URLFeatureCase { "IterationAndForEach", R"JS(
            const params = new URLSearchParams("a=1&a=2&b=3");
            const entries = [["a", "1"], ["a", "2"], ["b", "3"]];
            arrayEqual(Array.from(params), entries);
            arrayEqual(Array.from(params.entries()), entries);
            arrayEqual(Array.from(params.keys()), ["a", "a", "b"]);
            arrayEqual(Array.from(params.values()), ["1", "2", "3"]);
            const receiver = {};
            const visited = [];
            equal(params.forEach(function(value, key, object) {
                equal(this, receiver);
                equal(object, params);
                visited.push([key, value]);
            }, receiver), undefined);
            arrayEqual(visited, entries);
        )JS" },
		URLFeatureCase { "LiveIteration", R"JS(
            const params = new URLSearchParams("a=1");
            const iterator = params.entries();
            arrayEqual(iterator.next().value, ["a", "1"]);
            params.append("b", "2");
            arrayEqual(iterator.next().value, ["b", "2"]);
            equal(iterator.next().done, true);
        )JS" },
		URLFeatureCase { "IteratorRemainsExhausted", R"JS(
            const params = new URLSearchParams("a=1");
            const iterator = params.entries();
            arrayEqual(iterator.next().value, ["a", "1"]);
            equal(iterator.next().done, true);
            params.append("b", "2");
            equal(iterator.next().done, true);
            equal(iterator.next().value, undefined);
        )JS" },
		URLFeatureCase { "IterableInputsAndCustomIterator", R"JS(
            const source = {
                *[Symbol.iterator]() {
                    yield new Set(["a", "1"]);
                    yield ["a", "2"];
                }
            };
            equal(new URLSearchParams(source).toString(), "a=1&a=2");
            const original = new URLSearchParams("old=value");
            original[Symbol.iterator] = function*() { yield ["new", "value"]; };
            equal(new URLSearchParams(original).toString(), "new=value");
        )JS" },
		URLFeatureCase { "RecordOwnProperties", R"JS(
            const record = Object.create({ inherited: "ignored" });
            record.name = "value";
            Object.defineProperty(record, "hidden", {value: "ignored"});
            const params = new URLSearchParams(record);
            equal(params.size, 1);
            equal(params.get("name"), "value");
            equal(params.has("inherited"), false);
            equal(params.has("hidden"), false);
        )JS" },
		URLFeatureCase { "PreservesIteratorConversionExceptionAndClosesIterator", R"JS(
            const original = new Error("Cannot convert parameter");
            let closed = false;
            const source = {
                *[Symbol.iterator]() {
                    try {
                        yield ["name", {toString() { throw original; }}];
                    } finally { closed = true; }
                }
            };
            let caught = false;
            try { new URLSearchParams(source); } catch (error) {
                caught = true;
                equal(error, original);
            }
            equal(caught, true);
            equal(closed, true);
        )JS" },
		URLFeatureCase { "ForEachObservesMutations", R"JS(
            const params = new URLSearchParams("a=1");
            const visited = [];
            params.forEach((value, key) => {
                visited.push([key, value]);
                if (key === "a") params.append("b", "2");
            });
            arrayEqual(visited, [["a", "1"], ["b", "2"]]);
        )JS" },
		URLFeatureCase { "FormEncodingAndEmptyValues", R"JS(
            const params = new URLSearchParams();
            params.append("a b", "+~&=\u00e9");
            equal(params.toString(), "a+b=%2B%7E%26%3D%C3%A9");
            equal(String(params), params.toString());
            const empty = new URLSearchParams("a&=b&&c=");
            equal(empty.get("a"), "");
            equal(empty.get(""), "b");
            equal(empty.get("c"), "");
            equal(empty.toString(), "a=&=b&c=");
            const nul = new URLSearchParams([["a\u0000b", "c\u0000d"]]);
            equal(nul.toString(), "a%00b=c%00d");
            equal(nul.get("a\u0000b"), "c\u0000d");
        )JS" },
		URLFeatureCase { "StringCoercion", R"JS(
            const params = new URLSearchParams();
            params.append(1, false);
            equal(params.get("1"), "false");
            equal(params.toString(), "1=false");
            throwsTypeError(() => params.append(Symbol("name"), "value"));
        )JS" },
		URLFeatureCase { "InterfaceShape", R"JS(
            equal(URLSearchParams.length, 0);
            equal(URLSearchParams.prototype.constructor, URLSearchParams);
            const iterator = Object.getOwnPropertyDescriptor(URLSearchParams.prototype, Symbol.iterator);
            equal(iterator.value, URLSearchParams.prototype.entries);
            equal(iterator.enumerable, false);
            equal(iterator.writable, true);
            equal(iterator.configurable, true);
            const params = new URLSearchParams();
            equal(Object.prototype.toString.call(params), "[object URLSearchParams]");
            const size = Object.getOwnPropertyDescriptor(URLSearchParams.prototype, "size");
            equal(typeof size.get, "function");
            equal(size.set, undefined);
            throwsTypeError(() => size.get.call({}));
            class DerivedParams extends URLSearchParams {}
            const derived = new DerivedParams("a=1");
            equal(derived instanceof DerivedParams, true);
            equal(derived instanceof URLSearchParams, true);
            equal(derived.get("a"), "1");
        )JS" },
		URLFeatureCase { "RequiredArgumentsAndReceiverChecks", R"JS(
            const params = new URLSearchParams();
            throwsTypeError(() => URLSearchParams("a=1"));
            throwsTypeError(() => params.append("a"));
            throwsTypeError(() => params.set("a"));
            throwsTypeError(() => params.get());
            throwsTypeError(() => params.getAll());
            throwsTypeError(() => params.has());
            throwsTypeError(() => params.delete());
            throwsTypeError(() => params.forEach());
            throwsTypeError(() => URLSearchParams.prototype.get.call({}, "a"));
            throwsTypeError(() => URLSearchParams.prototype.toString.call({}));
        )JS" } ),
	[]( const testing::TestParamInfo< URLFeatureCase >& info ) { return info.param.name; } );

TEST( DownloaderURLBindings, CollectsURLSearchParamsAndIteratorCycles )
{
	auto runtime { std::make_shared< idhan::js::IDHANJSRuntime >() };
	idhan::js::requireJS( idhan::js::installBindings( runtime ) );
	constexpr std::string_view script { R"JS(
        (() => {
            for (let index = 0; index < 100; ++index) {
                const url = new URL("https://example.com/?a=1");
                const params = url.searchParams;
                params.url = url;
                params.iterator = params.entries();
                params.iterator.next();
            }
        })();
    )JS" };

	// Warm any lazy intrinsic allocations before comparing the live object counts.
	{
		idhan::js::JSValueHandle result {
			runtime, JS_Eval( runtime->context(), script.data(), script.size(), "<url-gc-test>", JS_EVAL_TYPE_GLOBAL )
		};
		ASSERT_FALSE( result.isException() );
	}

	JS_RunGC( runtime->runtime() );
	JSMemoryUsage before {};
	JS_ComputeMemoryUsage( runtime->runtime(), &before );

	{
		idhan::js::JSValueHandle result {
			runtime, JS_Eval( runtime->context(), script.data(), script.size(), "<url-gc-test>", JS_EVAL_TYPE_GLOBAL )
		};
		ASSERT_FALSE( result.isException() );
	}

	JS_RunGC( runtime->runtime() );
	JSMemoryUsage after {};
	JS_ComputeMemoryUsage( runtime->runtime(), &after );
	EXPECT_EQ( after.obj_count, before.obj_count );
}

} // namespace idhan::downloader::tests
