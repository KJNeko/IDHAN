#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"
#include "idhan/downloader/handles/JSValueHandle.hpp"

namespace idhan::downloader::tests::objects
{

struct BindingChild
{
	[[= js::Constructor {}]] BindingChild() = default;

	explicit BindingChild( int count ) : m_count( count ) {}

	[[= js::Getter( "count" )]] int m_count {};

	[[= js::Method( "bump" )]] void bump() { ++m_count; }
};

struct BindingParent
{
	[[= js::Constructor {}]] BindingParent() = default;

	[[= js::Getter( "child" )]][ [= js::Setter( "child" )] ] std::shared_ptr< BindingChild > m_child;
	[[= js::Getter( "count" )]][ [= js::Setter( "count" )] ] int m_count {};

	[[= js::Method( "replaceChild" )]] void replaceChild() { m_child = std::make_shared< BindingChild >(); }

	[[= js::Method( "sharedChild" )]] std::shared_ptr< BindingChild > sharedChild() const { return m_child; }

	[[= js::Method( "makeChild" )]] static BindingChild makeChild() { return BindingChild {}; }
};

struct BindingHiddenChild
{
	[[= js::Method( "id" )]] int id() const { return 1; }
};

struct BindingHiddenOwner
{
	[[= js::Constructor {}]] BindingHiddenOwner() = default;

	[[= js::Getter( "hidden" )]] std::shared_ptr< BindingHiddenChild > m_hidden {
		std::make_shared< BindingHiddenChild >()
	};
};

struct BindingConversion
{
	[[= js::Constructor {}]] BindingConversion(
		bool enabled,
		double ratio,
		int count,
		std::vector< int > values,
		std::optional< std::string > label ) :
	  m_enabled( enabled ),
	  m_ratio( ratio ),
	  m_count( count ),
	  m_values( std::move( values ) ),
	  m_label( std::move( label ) )
	{}

	[[= js::Method( "enabled" )]] bool enabled() const { return m_enabled; }

	[[= js::Method( "ratio" )]] double ratio() const { return m_ratio; }

	[[= js::Method( "count" )]] int count() const { return m_count; }

	[[= js::Method( "values" )]] std::vector< int > values() const { return m_values; }

	[[= js::Method( "label" )]] std::optional< std::string > label() const { return m_label; }

	[[= js::Method( "setEnabled" )]] void setEnabled( bool enabled ) { m_enabled = enabled; }

	[[= js::Method( "setRatio" )]] void setRatio( double ratio ) { m_ratio = ratio; }

	[[= js::Method( "setCount" )]] void setCount( int count ) { m_count = count; }

	[[= js::Method( "sumValues" )]] int sumValues( std::vector< int > values ) const
	{
		int result {};
		for ( const auto value : values ) result += value;
		return result;
	}

	[[= js::Method( "optionalOrDefault" )]] std::string optionalOrDefault( std::optional< std::string > value ) const
	{
		return value.value_or( "missing" );
	}

	[[= js::Method( "largeValue" )]] std::uint64_t largeValue() const
	{
		return std::numeric_limits< std::uint64_t >::max();
	}

	bool m_enabled {};
	double m_ratio {};
	int m_count {};
	std::vector< int > m_values;
	std::optional< std::string > m_label;
};

struct BindingOverload
{
	[[= js::Constructor {}]] explicit BindingOverload( std::string ) : m_kind( "string" ) {}

	[[= js::Constructor {}]] explicit BindingOverload( int ) : m_kind( "int" ) {}

	[[= js::Constructor {}]] explicit BindingOverload( bool ) : m_kind( "bool" ) {}

	[[= js::Constructor {}]] explicit BindingOverload( std::shared_ptr< BindingChild > ) : m_kind( "object" ) {}

	[[= js::Method( "kind" )]] std::string kind() const { return m_kind; }

	std::string m_kind;
};

struct BindingAmbiguousOverload
{
	[[= js::Constructor {}]] explicit BindingAmbiguousOverload( std::string ) {}

	[[= js::Constructor {}]] explicit BindingAmbiguousOverload( std::optional< std::string > ) {}

	[[= js::Method( "noop" )]] void noop() {}
};

struct BindingNoMatchingOverload
{
	[[= js::Constructor {}]] explicit BindingNoMatchingOverload( int ) {}

	[[= js::Constructor {}]] explicit BindingNoMatchingOverload( bool ) {}

	[[= js::Method( "noop" )]] void noop() {}
};

} // namespace idhan::downloader::tests::objects

namespace idhan::downloader::tests
{

void checkBindingScript( std::string_view script )
{
	auto runtime = std::make_shared< idhan::js::IDHANJSRuntime >();
	idhan::js::requireJS( idhan::js::installBindings( runtime ) );

	idhan::js::JSValueHandle result {
		runtime, JS_Eval( runtime->context(), script.data(), script.size(), "<binding-test>", JS_EVAL_TYPE_GLOBAL )
	};

	if ( result.isException() )
	{
		idhan::js::JSValueHandle error { runtime, JS_GetException( runtime->context() ) };

		FAIL() << error.toString().value_or( "Failed to format JavaScript error" );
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

        const failure = {};
        let caught;
        try {
            params.forEach(function() {
                "use strict";
                check(this === undefined, "Omitted callback receiver should be undefined");
                throw failure;
            });
        } catch (error) {
            caught = error;
        }
        check(caught === failure, "forEach replaced the thrown value");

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

std::shared_ptr< idhan::js::IDHANJSRuntime > createObjectRuntime()
{
	auto runtime { std::make_shared< idhan::js::IDHANJSRuntime >() };
	idhan::js::requireJS( js::installClassBindings< objects::BindingChild >( runtime ) );
	idhan::js::requireJS( js::installClassBindings< objects::BindingParent >( runtime ) );
	idhan::js::requireJS( js::installClassBindings< objects::BindingHiddenOwner >( runtime ) );

	return runtime;
}

std::shared_ptr< idhan::js::IDHANJSRuntime > createConversionRuntime()
{
	auto runtime { createObjectRuntime() };
	idhan::js::requireJS( js::installClassBindings< objects::BindingConversion >( runtime ) );
	idhan::js::requireJS( js::installClassBindings< objects::BindingOverload >( runtime ) );
	idhan::js::requireJS( js::installClassBindings< objects::BindingAmbiguousOverload >( runtime ) );
	idhan::js::requireJS( js::installClassBindings< objects::BindingNoMatchingOverload >( runtime ) );

	return runtime;
}

void checkObjectScript( std::string_view script )
{
	auto runtime { createObjectRuntime() };

	idhan::js::JSValueHandle result {
		runtime, JS_Eval( runtime->context(), script.data(), script.size(), "<object-test>", JS_EVAL_TYPE_GLOBAL )
	};

	if ( result.isException() )
	{
		idhan::js::JSValueHandle error { runtime, JS_GetException( runtime->context() ) };

		FAIL() << error.toString().value_or( "Failed to format JavaScript error" );
	}
}

void checkConversionScript( std::string_view script )
{
	auto runtime { createConversionRuntime() };
	idhan::js::JSValueHandle result {
		runtime, JS_Eval( runtime->context(), script.data(), script.size(), "<conversion-test>", JS_EVAL_TYPE_GLOBAL )
	};

	if ( result.isException() )
	{
		idhan::js::JSValueHandle error { runtime, JS_GetException( runtime->context() ) };

		FAIL() << error.toString().value_or( "Failed to format JavaScript error" );
	}
}

constexpr std::string_view object_script_helpers { R"JS(
        "use strict";

        function check(condition, message) {
            if (!condition) throw new Error(message);
        }

        function expectError(type, callback, message) {
            try {
                callback();
            } catch (error) {
                if (error instanceof type) return;
                throw error;
            }

            throw new Error(message);
        }
)JS" };

TEST( DownloaderBindings, ObjectMembersKeepWrapperIdentity )
{
	std::string script { object_script_helpers };
	script += R"JS(
        const parent = new BindingParent();
        check(parent.child === null, "Empty object member must be null");

        parent.replaceChild();
        const first = parent.child;
        check(first instanceof BindingChild, "Object member has the wrong class");
        check(parent.child === first, "Object member returned a new wrapper");

        first.extra = "kept";
        check(parent.child.extra === "kept", "Expando property lost between reads");

        first.bump();
        check(parent.child.count === 1, "Wrapper does not share the native object");

        parent.replaceChild();
        check(parent.child !== first, "Replaced native kept the stale wrapper");
        check(parent.child === parent.child, "Replacement wrapper is not stable");
        check(first.count === 1, "Old wrapper lost its native object");
    )JS";

	checkObjectScript( script );
}

TEST( DownloaderBindings, ObjectMemberSetterSharesAssignedWrapper )
{
	std::string script { object_script_helpers };
	script += R"JS(
        const parent = new BindingParent();
        const child = new BindingChild();
        check(new BindingChild(42).count === 0, "An unannotated constructor accepted JavaScript arguments");

        parent.child = child;
        check(parent.child === child, "Assigned wrapper was not returned");

        child.bump();
        check(parent.child.count === 1, "Assigned wrapper does not share the native object");

        parent.child = null;
        check(parent.child === null, "Null assignment did not clear the member");

        expectError(TypeError, () => { parent.child = {}; }, "Plain object accepted as a bound object");
        expectError(TypeError, () => { parent.child = undefined; }, "Undefined accepted as a bound object");
        expectError(TypeError, () => { parent.child = new BindingParent(); }, "Wrong bound class accepted");
        check(parent.child === null, "Rejected assignment changed the member");
    )JS";

	checkObjectScript( script );
}

TEST( DownloaderBindings, ReturnedObjectsAreWrapped )
{
	std::string script { object_script_helpers };
	script += R"JS(
        const parent = new BindingParent();
        parent.replaceChild();

        const shared = parent.sharedChild();
        check(shared instanceof BindingChild, "Returned shared_ptr has the wrong class");
        check(shared !== parent.child, "Returned shared_ptr should get its own wrapper");

        shared.bump();
        check(parent.child.count === 1, "Returned shared_ptr does not share the native object");

        const made = BindingParent.makeChild();
        check(made instanceof BindingChild, "Returned value has the wrong class");
        made.bump();
        check(made.count === 1, "Returned value wrapper is unusable");
    )JS";

	checkObjectScript( script );
}

TEST( DownloaderBindings, CachedObjectMemberDoesNotKeepRuntimeAlive )
{
	std::weak_ptr< idhan::js::IDHANJSRuntime > runtime_weak;

	{
		auto runtime { createObjectRuntime() };
		runtime_weak = runtime;
		const std::string_view script { "const parent = new BindingParent(); parent.replaceChild(); parent.child;" };
		JSValue result {
			JS_Eval( runtime->context(), script.data(), script.size(), "<cache-teardown>", JS_EVAL_TYPE_GLOBAL )
		};

		ASSERT_FALSE( JS_IsException( result ) );
		JS_FreeValue( runtime->context(), result );
		runtime.reset();
	}

	EXPECT_TRUE( runtime_weak.expired() );
}

TEST( DownloaderBindings, ConstructorOverloadsPreferExactMatches )
{
	checkConversionScript( R"JS(
        function check(condition, message) {
            if (!condition) throw new Error(message);
        }

        check(new BindingOverload("value").kind() === "string", "String constructor failed");
        check(new BindingOverload(42).kind() === "int", "Exact integer constructor did not win over string coercion");
        check(new BindingOverload(true).kind() === "bool", "Exact boolean constructor did not win over string coercion");
        check(new BindingOverload(new BindingChild()).kind() === "object", "Bound-object constructor failed");

        function expectTypeError(callback) {
            try {
                callback();
            } catch (error) {
                if (error instanceof TypeError) return;
                throw error;
            }
            throw new Error("Expected TypeError");
        }

        expectTypeError(() => new BindingAmbiguousOverload(42));
        expectTypeError(() => new BindingNoMatchingOverload("not a number or boolean"));
    )JS" );
}

TEST( DownloaderBindings, ConvertsScalarsOptionalAndVectorsSafely )
{
	checkConversionScript( R"JS(
        function check(condition, message) {
            if (!condition) throw new Error(message);
        }

        function expectTypeError(callback) {
            try {
                callback();
            } catch (error) {
                if (error instanceof TypeError) return;
                throw error;
            }
            throw new Error("Expected TypeError");
        }

        const binding = new BindingConversion(true, 1.25, 4, [1, 2, 3]);
        check(binding.enabled() === true, "Boolean conversion failed");
        check(binding.ratio() === 1.25, "Floating-point conversion failed");
        check(binding.count() === 4, "Integer conversion failed");
        check(binding.values().join(",") === "1,2,3", "Vector conversion failed");
        check(binding.label() === null, "Missing optional constructor argument failed");
        check(binding.optionalOrDefault() === "missing", "Missing optional method argument failed");
        check(binding.optionalOrDefault("present") === "present", "Present optional method argument failed");
        check(binding.sumValues([4, 5, 6]) === 15, "Vector method argument failed");

        binding.setEnabled(false);
        binding.setRatio(-0.5);
        binding.setCount(-2147483648);
        check(binding.enabled() === false && binding.ratio() === -0.5, "Scalar setters failed");
        check(binding.count() === -2147483648, "Valid integer boundary failed");
        check(typeof binding.largeValue() === "number", "uint64_t did not return a Number");

        expectTypeError(() => binding.setEnabled(1));
        expectTypeError(() => binding.setRatio("1.5"));
        expectTypeError(() => binding.setCount(1.5));
        expectTypeError(() => binding.setCount(Number.NaN));
        expectTypeError(() => binding.setCount(2147483648));
        expectTypeError(() => binding.sumValues([1, "2"]));
    )JS" );
}

TEST( DownloaderBindings, DataMemberConversionFailuresThrow )
{
	std::string script { object_script_helpers };
	script += R"JS(
        const parent = new BindingParent();

        parent.count = 3;
        check(parent.count === 3, "Integral data member round trip failed");

        expectError(TypeError, () => { parent.count = "3"; }, "Non-number accepted for an integral member");
        check(parent.count === 3, "Rejected assignment changed the member");

        const setter = Object.getOwnPropertyDescriptor(BindingParent.prototype, "count").set;
        check(setter.length === 1, "Data member setter has the wrong arity");
        expectError(TypeError, () => setter.call(parent), "Setter accepted a missing argument");
        expectError(TypeError, () => setter.call({}, 1), "Setter accepted the wrong receiver");
    )JS";

	checkObjectScript( script );
}

TEST( DownloaderBindings, UninstalledObjectClassThrows )
{
	std::string script { object_script_helpers };
	script += R"JS(
        const owner = new BindingHiddenOwner();
        expectError(InternalError, () => owner.hidden, "Uninstalled class was wrapped");
    )JS";

	checkObjectScript( script );
}

TEST( DownloaderBindings, CollectsObjectMemberCycles )
{
	auto runtime { createObjectRuntime() };
	constexpr std::string_view script { R"JS(
        (() => {
            for (let index = 0; index < 100; ++index) {
                const parent = new BindingParent();
                parent.child = new BindingChild();
                parent.child.parent = parent;
            }
        })();
    )JS" };

	// Warm any lazy intrinsic allocations before comparing the live object counts.
	{
		idhan::js::JSValueHandle result {
			runtime,
			JS_Eval( runtime->context(), script.data(), script.size(), "<object-gc-test>", JS_EVAL_TYPE_GLOBAL )
		};
		ASSERT_FALSE( result.isException() );
	}

	JS_RunGC( runtime->runtime() );
	JSMemoryUsage before {};
	JS_ComputeMemoryUsage( runtime->runtime(), &before );

	{
		idhan::js::JSValueHandle result {
			runtime,
			JS_Eval( runtime->context(), script.data(), script.size(), "<object-gc-test>", JS_EVAL_TYPE_GLOBAL )
		};
		ASSERT_FALSE( result.isException() );
	}

	JS_RunGC( runtime->runtime() );
	JSMemoryUsage after {};
	JS_ComputeMemoryUsage( runtime->runtime(), &after );
	EXPECT_EQ( after.obj_count, before.obj_count );
}

} // namespace idhan::downloader::tests
