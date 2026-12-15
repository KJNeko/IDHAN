#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"

namespace idhan::downloader::tests::global_functions
{

[[= js::globalMethod( "echoFeature" )]] std::string echo( std::string value, std::optional< std::string > suffix )
{
	return value + suffix.value_or( "" );
}

[[= js::globalMethod( "optionalFeature" )]] std::optional< std::string > optional( std::optional< std::string > value )
{
	return value;
}

[[= js::globalMethod( "echoPromise" )]][ [= js::PromiseResult {}] ] std::string echoPromise( std::string value )
{
	return value;
}

[[= js::globalMethod( "requireFeature" )]] void require( std::string value )
{
	if ( value == "invalid" ) throw std::invalid_argument( "Invalid feature" );

	if ( value == "failure" ) throw std::runtime_error( "Feature failure" );
}

std::string hidden()
{
	return "Not exposed";
}

namespace nested
{

[[= js::globalMethod( "nestedFeature" )]] std::string hidden()
{
	return "Not exposed recursively";
}

} // namespace nested

} // namespace idhan::downloader::tests::global_functions

namespace idhan::downloader::tests
{

static js::JSValueHandle evaluateGlobalScript( js::IDHANJSRuntime& runtime, std::string_view source )
{
	return runtime.wrap(
		JS_Eval( runtime.context(), source.data(), source.size(), "<global-test>", JS_EVAL_TYPE_GLOBAL ) );
}

void checkGlobalScript( std::string_view source )
{
	auto runtime { std::make_shared< idhan::js::IDHANJSRuntime >() };
	idhan::js::requireJS( js::installGlobalMethods< ^^global_functions >( runtime ) );
	const auto result { evaluateGlobalScript( *runtime, source ) };
	if ( result.isException() )
	{
		idhan::js::JSValueHandle error { runtime, JS_GetException( runtime->context() ) };
		FAIL() << error.toString().value_or( "Failed to format JavaScript error" );
	}
}

TEST( DownloaderGlobalMethods, ExposesAnnotatedFreeFunctions )
{
	checkGlobalScript( R"JS(
        if (globalThis.echoFeature("quick", "js") !== "quickjs") throw new Error("Wrong return value");
        if (echoFeature.call({}, "detached") !== "detached") throw new Error("Unexpected receiver requirement");
        if (echoFeature.length !== 1 || optionalFeature.length !== 0 || requireFeature.length !== 1)
            throw new Error("Wrong required arity");
        if (typeof echo !== "undefined" || typeof hidden !== "undefined" || typeof nestedFeature !== "undefined")
            throw new Error("Unannotated or nested function exposed");
        if (requireFeature("valid") !== undefined) throw new Error("Wrong void conversion");
    )JS" );
}

TEST( DownloaderGlobalMethods, ConvertsOptionalArgumentsAndResults )
{
	checkGlobalScript( R"JS(
        if (echoFeature("value") !== "value" || echoFeature("value", undefined) !== "value")
            throw new Error("Omitted optional argument failed");
        if (optionalFeature() !== null || optionalFeature(undefined) !== null)
            throw new Error("Missing optional result must become null");
        if (optionalFeature("value") !== "value") throw new Error("Present optional result failed");
        if (echoFeature(42) !== "42") throw new Error("String conversion failed");
    )JS" );
}

TEST( DownloaderGlobalMethods, PreservesConversionErrorsAndChecksArity )
{
	checkGlobalScript( R"JS(
        let missing = false;
        try { echoFeature(); }
        catch (error) { missing = error instanceof TypeError; }
        if (!missing) throw new Error("Missing required argument accepted");

        const original = new Error("Original conversion error");
        let caught = false;
        try { echoFeature({toString() { throw original; }}); }
        catch (error) { caught = error === original; }
        if (!caught) throw new Error("Conversion exception was replaced");
        if (echoFeature("after") !== "after") throw new Error("Context unusable after exception");
    )JS" );
}

TEST( DownloaderGlobalMethods, TranslatesNativeExceptions )
{
	checkGlobalScript( R"JS(
        let invalid = false;
        try { requireFeature("invalid"); }
        catch (error) { invalid = error instanceof TypeError && error.message === "Invalid feature"; }
        if (!invalid) throw new Error("Native invalid_argument translation failed");

        let failure = false;
        try { requireFeature("failure"); }
        catch (error) { failure = error instanceof InternalError && error.message === "Feature failure"; }
        if (!failure) throw new Error("Native runtime_error translation failed");
    )JS" );
}

TEST( DownloaderGlobalMethods, PromiseBindingResolvesValuesAndRejectsConversionErrors )
{
	const auto runtime { std::make_shared< js::IDHANJSRuntime >() };
	js::requireJS( js::installGlobalMethods< ^^global_functions >( runtime ) );
	const auto fulfilled { evaluateGlobalScript( *runtime, "echoPromise('value')" ) };
	ASSERT_EQ( JS_PromiseState( runtime->context(), fulfilled.get() ), JS_PROMISE_FULFILLED );
	EXPECT_EQ( runtime->wrap( JS_PromiseResult( runtime->context(), fulfilled.get() ) ).toString(), "value" );

	const auto missing { evaluateGlobalScript( *runtime, "echoPromise()" ) };
	EXPECT_EQ( JS_PromiseState( runtime->context(), missing.get() ), JS_PROMISE_REJECTED );

	const auto rejected { evaluateGlobalScript( *runtime, "echoPromise({toString() { throw 'conversion error'; }})" ) };
	ASSERT_EQ( JS_PromiseState( runtime->context(), rejected.get() ), JS_PROMISE_REJECTED );
	EXPECT_EQ( runtime->wrap( JS_PromiseResult( runtime->context(), rejected.get() ) ).toString(), "conversion error" );
}

} // namespace idhan::downloader::tests
