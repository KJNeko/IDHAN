#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/handles/JSArray.hpp"
#include "idhan/downloader/handles/JSMethod.hpp"
#include "idhan/downloader/handles/ScopedJSAtom.hpp"

namespace idhan::js::tests
{

static_assert( !std::is_copy_constructible_v< JSValueHandle > );
static_assert( !std::is_copy_constructible_v< JSObject > );
static_assert( !std::is_copy_constructible_v< JSArray > );
static_assert( !std::is_copy_constructible_v< JSFunc > );
static_assert( !std::is_copy_constructible_v< JSMethod > );
static_assert( std::is_move_constructible_v< JSMethod > );
static_assert( !std::is_assignable_v< JSArray&, JSValueHandle > );
static_assert( !std::is_assignable_v< JSFunc&, JSObject > );

static JSValue readMarker( JSContext* context, JSValueConst receiver, int, JSValueConst* )
{
	return JS_GetPropertyStr( context, receiver, "marker" );
}

TEST( JSHandles, RejectsValuesOfTheWrongType )
{
	auto runtime { std::make_shared< IDHANJSRuntime >() };
	auto context { runtime->sharedContext() };
	JSValueHandle number { context, JS_NewInt32( context.get(), 7 ) };
	auto object { requireJS( JSObject::create( context ) ) };

	EXPECT_FALSE( JSObject::fromValue( number.duplicate() ).has_value() );
	EXPECT_FALSE( JSArray::fromValue( object.duplicate() ).has_value() );
	EXPECT_FALSE( JSPromise::fromValue( object.duplicate() ).has_value() );
	EXPECT_FALSE( JSFunc::fromValue( object.duplicate() ).has_value() );
	EXPECT_FALSE( JSMethod::bind( object.duplicate(), number.duplicate() ).has_value() );

	requireJS( object.defineProperty( "method", number ) );
	EXPECT_FALSE( object.getMethod( "method" ).has_value() );
}

TEST( JSHandles, AdoptsObjectsWithoutCreatingAnotherObject )
{
	auto runtime { std::make_shared< IDHANJSRuntime >() };
	auto prototype { requireJS( JSObject::create( runtime->sharedContext() ) ) };
	auto adopted { requireJS( JSObject::fromValue( prototype.duplicate() ) ) };
	auto child { requireJS( JSObject::createWithPrototype( prototype ) ) };
	auto actual_prototype { requireJS( child.getPrototype() ) };

	EXPECT_TRUE( JS_StrictEq( runtime->context(), adopted.get(), prototype.get() ) );
	EXPECT_FALSE( JS_StrictEq( runtime->context(), child.get(), prototype.get() ) );
	EXPECT_TRUE( JS_StrictEq( runtime->context(), actual_prototype.get(), prototype.get() ) );
}

TEST( JSHandles, BoundMethodKeepsItsReceiverAlive )
{
	auto runtime { std::make_shared< IDHANJSRuntime >() };
	std::optional< JSMethod > method;

	{
		auto object { requireJS( JSObject::create( runtime->sharedContext() ) ) };
		JSValueHandle marker { runtime, JS_NewInt32( runtime->context(), 42 ) };
		requireJS( object.defineProperty( "marker", marker ) );
		requireJS( object.defineMethod( "readMarker", readMarker, 0 ) );
		method.emplace( requireJS( object.getMethod( "readMarker" ) ) );
	}

	auto result { requireJS( method->call() ) };
	EXPECT_FALSE( result.isException() );
	EXPECT_EQ( requireJS( result.toString() ), "42" );
}

TEST( JSHandles, ArraySupportsIndexedAndObjectOperations )
{
	auto runtime { std::make_shared< IDHANJSRuntime >() };
	auto array { requireJS( JSArray::create( runtime->sharedContext() ) ) };
	JSValueHandle element { runtime, JS_NewInt32( runtime->context(), 17 ) };
	requireJS( array.setElement( 0, element ) );
	auto result { requireJS( array.getElement( 0 ) ) };
	auto length { requireJS( array.getProperty( "length" ) ) };

	EXPECT_EQ( requireJS( result.toString() ), "17" );
	EXPECT_EQ( requireJS( length.toString() ), "1" );

	auto global { requireJS( JSObject::global( runtime->sharedContext() ) ) };
	auto symbol { requireJS( global.getProperty( "Symbol" ).and_then( JSObject::fromValue ) ) };
	auto iterator_symbol { requireJS( symbol.getProperty( "iterator" ) ) };
	auto iterator_atom { requireJS( ScopedJSAtom::fromValue( iterator_symbol ) ) };
	auto iterator_method { requireJS( array.getMethod( iterator_atom.get() ) ) };
	auto iterator { requireJS( iterator_method.call().and_then( JSObject::fromValue ) ) };
	auto next { requireJS( iterator.getMethod( "next" ) ) };
	auto step { requireJS( next.call().and_then( JSObject::fromValue ) ) };
	auto value { requireJS( step.getProperty( "value" ) ) };

	EXPECT_EQ( requireJS( value.toString() ), "17" );
}

TEST( JSHandles, RejectsValuesFromAnotherRuntime )
{
	auto runtime { std::make_shared< IDHANJSRuntime >() };
	auto other_runtime { std::make_shared< IDHANJSRuntime >() };
	auto object { requireJS( JSObject::create( runtime->sharedContext() ) ) };
	auto array { requireJS( JSArray::create( runtime->sharedContext() ) ) };
	auto foreign { requireJS( JSObject::create( other_runtime->sharedContext() ) ) };
	auto function { requireJS( JSFunc::create( runtime->sharedContext(), "readMarker", readMarker, 0 ) ) };

	EXPECT_FALSE( object.defineProperty( "foreign", foreign ).has_value() );
	EXPECT_FALSE( array.setElement( 0, foreign ).has_value() );
	EXPECT_FALSE( function.callWithReceiver( foreign ).has_value() );
	EXPECT_FALSE( JSMethod::bind( foreign.duplicate(), function.duplicate() ).has_value() );
	EXPECT_FALSE( JSObject::createClassObject( runtime->sharedContext(), foreign, 0 ).has_value() );
}

TEST( JSHandles, KeepsContextAliveWithoutKeepingRuntimeWrapperAlive )
{
	std::optional< JSObject > object;
	std::weak_ptr< IDHANJSRuntime > owner;

	{
		auto runtime { std::make_shared< IDHANJSRuntime >() };
		owner = runtime;
		object.emplace( requireJS( JSObject::create( runtime->sharedContext() ) ) );
	}

	EXPECT_TRUE( owner.expired() );
	JSValueHandle marker { object->context(), JS_NewInt32( object->context().get(), 23 ) };
	requireJS( object->defineProperty( "marker", marker ) );
	auto result { requireJS( object->getProperty( "marker" ) ) };
	EXPECT_EQ( requireJS( result.toString() ), "23" );
}

TEST( JSHandles, ResolvesAndRejectsPromisesWithActualValues )
{
	auto runtime { std::make_shared< IDHANJSRuntime >() };
	auto [ promise, pending ] { requireJS( runtime->createPromise() ) };
	JSValueHandle value { runtime, JS_NewInt32( runtime->context(), 31 ) };
	requireJS( pending.resolve( value.duplicate() ) );
	EXPECT_EQ( promise.state(), JS_PROMISE_FULFILLED );
	auto result { promise.settledValue() };
	ASSERT_TRUE( result.has_value() );
	EXPECT_EQ( requireJS( result->toString() ), "31" );
	EXPECT_FALSE( pending.resolve( value.duplicate() ).has_value() );

	auto [ rejected, rejection ] { requireJS( runtime->createPromise() ) };
	auto error { JSException::typeError( runtime->sharedContext(), "failure with %s preserved" ) };
	auto original { error.value().duplicate() };
	requireJS( rejection.reject( std::move( error ) ) );
	EXPECT_EQ( rejected.state(), JS_PROMISE_REJECTED );
	auto reason { rejected.settledValue() };
	ASSERT_TRUE( reason.has_value() );
	EXPECT_TRUE( JS_StrictEq( runtime->context(), reason->get(), original.get() ) );
}

TEST( JSHandles, PropertyLookupPreservesThrownValue )
{
	auto runtime { std::make_shared< IDHANJSRuntime >() };
	constexpr char source[] { "({ marker: {}, get method() { throw this.marker; } })" };
	auto object { requireJS(
		JSObject::fromValue( runtime->wrap(
			JS_Eval( runtime->context(), source, sizeof( source ) - 1, "<test>", JS_EVAL_TYPE_GLOBAL ) ) ) ) };
	auto marker { requireJS( object.getProperty( "marker" ) ) };
	auto method_e { object.getMethod( "method" ) };

	ASSERT_FALSE( method_e.has_value() );
	EXPECT_TRUE( JS_StrictEq( runtime->context(), marker.get(), method_e.error().value().get() ) );
}

TEST( JSHandles, OwnKeysKeepTheirContextAlive )
{
	auto keys { []
	            {
					auto runtime { std::make_shared< IDHANJSRuntime >() };
					auto object { requireJS( JSObject::create( runtime->sharedContext() ) ) };
					requireJS( object.defineProperty( "ownedKey", runtime->createUndefined() ) );
					return requireJS( object.ownKeys() );
				}() };

	ASSERT_EQ( keys.size(), 1u );
	auto name { requireJS( keys.front().toValue().and_then( &JSValueHandle::toString ) ) };
	EXPECT_EQ( name, "ownedKey" );
}

} // namespace idhan::js::tests
