#include <gtest/gtest.h>

#include <memory>
#include <string_view>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"

namespace idhan::downloader::tests
{

TEST( DownloaderURLBindings, ConstructsAndNormalizesAbsoluteURL )
{
	auto runtime { std::make_shared< idhan::js::IDHANJSRuntime >() };
	idhan::js::requireJS( idhan::js::installBindings( runtime ) );

	constexpr std::string_view script { R"JS(
        const url = new URL("https://EXAMPLE.COM:443/directory/../path?query=value#fragment");

        if (!(url instanceof URL)) {
            throw new Error("URL instance has the wrong prototype");
        }

        url.toString();
    )JS" };

	idhan::js::JSValueHandle result {
		runtime, JS_Eval( runtime->context(), script.data(), script.size(), "<url-binding-test>", JS_EVAL_TYPE_GLOBAL )
	};

	if ( result.isException() )
	{
		idhan::js::JSValueHandle error { runtime, JS_GetException( runtime->context() ) };
		FAIL() << error.toString().value_or( "Failed to format JavaScript error" );
	}

	ASSERT_TRUE( result.isString() );
	EXPECT_EQ( idhan::js::requireJS( result.toString() ), "https://example.com/path?query=value#fragment" );
}

struct URLBaseCase
{
	const char* name;
	const char* script;
	const char* expected;
};

class DownloaderURLBaseBindings : public testing::TestWithParam< URLBaseCase >
{};

TEST_P( DownloaderURLBaseBindings, ResolvesAgainstBase )
{
	const auto& test { GetParam() };
	SCOPED_TRACE( test.script );

	auto runtime { std::make_shared< idhan::js::IDHANJSRuntime >() };
	idhan::js::requireJS( idhan::js::installBindings( runtime ) );

	const std::string_view script { test.script };
	idhan::js::JSValueHandle result {
		runtime, JS_Eval( runtime->context(), script.data(), script.size(), "<url-base-test>", JS_EVAL_TYPE_GLOBAL )
	};

	if ( result.isException() )
	{
		idhan::js::JSValueHandle error { runtime, JS_GetException( runtime->context() ) };
		FAIL() << error.toString().value_or( "Failed to format JavaScript error" );
	}

	ASSERT_TRUE( result.isString() );
	EXPECT_EQ( idhan::js::requireJS( result.toString() ), test.expected );
}

INSTANTIATE_TEST_SUITE_P(
	BaseConstructor,
	DownloaderURLBaseBindings,
	testing::Values(
		URLBaseCase { "RelativePath",
		              R"JS(new URL("../image.png", "https://example.com/gallery/page").toString())JS",
		              "https://example.com/image.png" },
		URLBaseCase { "TrailingSlashBase",
		              R"JS(new URL("image.png", "https://example.com/gallery/").toString())JS",
		              "https://example.com/gallery/image.png" },
		URLBaseCase { "RootRelativePath",
		              R"JS(new URL("/image.png", "https://example.com/gallery/page").toString())JS",
		              "https://example.com/image.png" },
		URLBaseCase { "QueryOnly",
		              R"JS(new URL("?new=2", "https://example.com/page?old=1#part").toString())JS",
		              "https://example.com/page?new=2" },
		URLBaseCase { "FragmentOnly",
		              R"JS(new URL("#new", "https://example.com/page?q=1#old").toString())JS",
		              "https://example.com/page?q=1#new" },
		URLBaseCase { "EmptyInput",
		              R"JS(new URL("", "https://example.com/page?q=1#old").toString())JS",
		              "https://example.com/page?q=1" },
		URLBaseCase { "AbsoluteInput",
		              R"JS(new URL("https://OTHER.EXAMPLE:443/path", "https://example.com/gallery/").toString())JS",
		              "https://other.example/path" } ),
	[]( const testing::TestParamInfo< URLBaseCase >& info ) { return info.param.name; } );

TEST( DownloaderURLBindings, RejectsInvalidBaseWithTypeError )
{
	auto runtime { std::make_shared< idhan::js::IDHANJSRuntime >() };
	idhan::js::requireJS( idhan::js::installBindings( runtime ) );

	constexpr std::string_view script { R"JS(
        function expectTypeError(input, base) {
            try {
                new URL(input, base);
            } catch (error) {
                if (error instanceof TypeError) return;
                throw error;
            }

            throw new Error("Expected TypeError for an invalid base URL");
        }

        expectTypeError("image.png", "not a URL");
        // The base must be parsed even when the input is absolute.
        expectTypeError("https://example.com/image.png", "not a URL");
    )JS" };

	idhan::js::JSValueHandle result {
		runtime, JS_Eval( runtime->context(), script.data(), script.size(), "<url-base-test>", JS_EVAL_TYPE_GLOBAL )
	};

	if ( result.isException() )
	{
		idhan::js::JSValueHandle error { runtime, JS_GetException( runtime->context() ) };
		FAIL() << error.toString().value_or( "Failed to format JavaScript error" );
	}
}

} // namespace idhan::downloader::tests
