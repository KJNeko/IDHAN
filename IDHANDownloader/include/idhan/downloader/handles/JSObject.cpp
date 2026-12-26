#include "JSObject.hpp"

#include <cstdint>
#include <memory>
#include <utility>

#include "JSFunc.hpp"
#include "JSMethod.hpp"
#include "ScopedJSAtom.hpp"

namespace idhan::js
{

static std::expected< void, JSException > validatePrototype( const JSValueHandle& prototype )
{
	if ( !prototype.context() ) return std::unexpected { JSException { "JavaScript prototype requires a context" } };

	if ( prototype.isObject() ) return {};

	if ( prototype.isNull() ) return {};

	return std::unexpected {
		JSException::typeError( prototype.context(), "JavaScript prototype must be an object or null" )
	};
}

JSObject::JSObject( JSValueHandle value ) : JSValueHandle( std::move( value ) )
{}

std::expected< JSObject, JSException > JSObject::fromValue( JSValueHandle value )
{
	if ( value.isException() ) return std::unexpected { JSException::take( value.context() ) };

	if ( !value.isObject() )
		return std::unexpected { JSException::typeError( value.context(), "Expected a JavaScript object" ) };

	return JSObject { std::move( value ) };
}

std::expected< JSObject, JSException > JSObject::create( const std::shared_ptr< JSContext >& context )
{
	if ( !context ) return std::unexpected { JSException { "JavaScript object requires a context" } };

	return checked( context, JS_NewObject( context.get() ) ).and_then( JSObject::fromValue );
}

std::expected< JSObject, JSException > JSObject::createWithPrototype( const JSValueHandle& prototype )
{
	auto prototype_e { validatePrototype( prototype ) };

	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	return checked( prototype.context(), JS_NewObjectProto( prototype.context().get(), prototype.get() ) )
	    .and_then( JSObject::fromValue );
}

std::expected< JSObject, JSException > JSObject::createClassObject(
	const std::shared_ptr< JSContext >& context,
	const JSValueHandle& prototype,
	JSClassID class_id )
{
	if ( !context ) return std::unexpected { JSException { "JavaScript object requires a context" } };

	auto prototype_e { validatePrototype( prototype ) };

	if ( !prototype_e.has_value() ) return std::unexpected { std::move( prototype_e.error() ) };

	if ( JS_GetRuntime( context.get() ) != JS_GetRuntime( prototype.context().get() ) )
	{
		return std::unexpected { JSException::typeError( context, "JavaScript values belong to different runtimes" ) };
	}

	return checked( context, JS_NewObjectProtoClass( context.get(), prototype.get(), class_id ) )
	    .and_then( JSObject::fromValue );
}

std::expected< JSObject, JSException > JSObject::global( const std::shared_ptr< JSContext >& context )
{
	if ( !context ) return std::unexpected { JSException { "JavaScript object requires a context" } };

	return checked( context, JS_GetGlobalObject( context.get() ) ).and_then( JSObject::fromValue );
}

std::expected< ScopedJSAtom, JSException > JSObject::atomOf( const char* name ) const
{
	if ( name == nullptr )
		return std::unexpected { JSException::typeError( context(), "Property name must not be null" ) };

	ScopedJSAtom atom { context(), JS_NewAtom( context().get(), name ) };

	if ( atom.get() == JS_ATOM_NULL ) return std::unexpected { JSException::take( context() ) };

	return atom;
}

std::expected< JSValueHandle, JSException > JSObject::getProperty( JSAtom atom ) const
{
	return checked( context(), JS_GetProperty( context().get(), get(), atom ) );
}

std::expected< JSValueHandle, JSException > JSObject::getProperty( const char* name ) const
{
	return atomOf( name ).and_then( [ this ]( const ScopedJSAtom& atom ) { return getProperty( atom.get() ); } );
}

std::expected< std::vector< ScopedJSAtom >, JSException > JSObject::ownKeys() const
{
	const auto& owner { context() };
	auto* ctx { owner.get() };
	JSPropertyEnum* properties {};
	std::uint32_t count {};
	const int flags { JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK };
	const int status { JS_GetOwnPropertyNames( ctx, &properties, &count, get(), flags ) };

	if ( status < 0 ) return std::unexpected { JSException::take( owner ) };

	auto free_properties { [ ctx, count ]( JSPropertyEnum* entries ) { JS_FreePropertyEnum( ctx, entries, count ); } };
	const std::unique_ptr< JSPropertyEnum[], decltype( free_properties ) > entries { properties, free_properties };
	std::vector< ScopedJSAtom > keys;
	keys.reserve( count );

	for ( std::uint32_t index {}; index < count; ++index )
	{
		keys.emplace_back( owner, std::exchange( entries[ index ].atom, JS_ATOM_NULL ) );
	}

	return keys;
}

std::expected< bool, JSException > JSObject::isOwnEnumerable( JSAtom atom ) const
{
	const auto& owner { context() };
	JSPropertyDescriptor descriptor {};
	const int status { JS_GetOwnProperty( owner.get(), &descriptor, get(), atom ) };

	if ( status < 0 ) return std::unexpected { JSException::take( owner ) };

	if ( status == 0 ) return false;

	const JSValueHandle value { owner, descriptor.value };
	const JSValueHandle getter { owner, descriptor.getter };
	const JSValueHandle setter { owner, descriptor.setter };
	return ( descriptor.flags & JS_PROP_ENUMERABLE ) != 0;
}

std::expected< void, JSException > JSObject::forEachOwnEnumerable(
	const std::function< std::expected< void, JSException >( const JSValueHandle& key, JSAtom atom ) >& visit ) const
{
	auto keys_e { ownKeys() };

	if ( !keys_e.has_value() ) return std::unexpected { std::move( keys_e.error() ) };

	for ( const auto& atom : *keys_e )
	{
		auto enumerable_e { isOwnEnumerable( atom.get() ) };

		if ( !enumerable_e.has_value() ) return std::unexpected { std::move( enumerable_e.error() ) };

		if ( !*enumerable_e ) continue;

		auto key_e { atom.toValue() };

		if ( !key_e.has_value() ) return std::unexpected { std::move( key_e.error() ) };

		auto visited_e { visit( *key_e, atom.get() ) };

		if ( !visited_e.has_value() ) return std::unexpected { std::move( visited_e.error() ) };
	}

	return {};
}

std::expected< JSValueHandle, JSException > JSObject::getPrototype() const
{
	return checked( context(), JS_GetPrototype( context().get(), get() ) );
}

std::expected< JSMethod, JSException > JSObject::getMethod( JSAtom atom ) const
{
	return getProperty( atom ).and_then( [ this ]( JSValueHandle function )
	                                     { return JSMethod::bind( duplicate(), std::move( function ) ); } );
}

std::expected< JSMethod, JSException > JSObject::getMethod( const char* name ) const
{
	return atomOf( name ).and_then( [ this ]( const ScopedJSAtom& atom ) { return getMethod( atom.get() ); } );
}

std::expected< void, JSException > JSObject::setProperty( const char* name, const JSValueHandle& value ) const
{
	auto runtime_e { requireSameRuntime( value ) };

	if ( !runtime_e.has_value() ) return std::unexpected { std::move( runtime_e.error() ) };

	return atomOf( name ).and_then(
		[ this, &value ]( const ScopedJSAtom& atom )
		{
			return checkedStatus(
				context(),
				JS_SetProperty( context().get(), get(), atom.get(), value.dupValue() ),
				"Failed to set JavaScript property" );
		} );
}

std::expected< void, JSException > JSObject::defineProperty( JSAtom atom, const JSValueHandle& value, int flags ) const
{
	auto runtime_e { requireSameRuntime( value ) };

	if ( !runtime_e.has_value() ) return std::unexpected { std::move( runtime_e.error() ) };

	return checkedStatus(
		context(),
		JS_DefinePropertyValue( context().get(), get(), atom, value.dupValue(), flags ),
		"Failed to define JavaScript property" );
}

std::expected< void, JSException > JSObject::defineProperty( const char* name, const JSValueHandle& value, int flags )
	const
{
	return atomOf( name ).and_then( [ this, &value, flags ]( const ScopedJSAtom& atom )
	                                { return defineProperty( atom.get(), value, flags ); } );
}

std::expected< void, JSException > JSObject::defineMethod( const char* name, JSCFunction* callback, int argument_count )
	const
{
	return JSFunc::create( context(), name, callback, argument_count )
	    .and_then( [ this, name ]( JSFunc function ) { return defineProperty( name, function ); } );
}

std::expected< void, JSException > JSObject::defineTag( JSAtom atom, const char* tag ) const
{
	return fromString( context(), tag )
	    .and_then( [ this, atom ]( JSValueHandle text )
	               { return defineProperty( atom, text, JS_PROP_CONFIGURABLE ); } );
}

std::expected< void, JSException > JSObject::defineAccessor(
	const char* name,
	const JSFunc& accessor,
	int accessor_flag ) const
{
	auto runtime_e { requireSameRuntime( accessor ) };

	if ( !runtime_e.has_value() ) return std::unexpected { std::move( runtime_e.error() ) };

	auto atom_e { atomOf( name ) };

	if ( !atom_e.has_value() ) return std::unexpected { std::move( atom_e.error() ) };

	const bool is_getter { accessor_flag == JS_PROP_HAS_GET };
	const JSValueConst getter { is_getter ? accessor.get() : JS_UNDEFINED };
	const JSValueConst setter { is_getter ? JS_UNDEFINED : accessor.get() };
	const int flags {
		accessor_flag | JS_PROP_HAS_ENUMERABLE | JS_PROP_ENUMERABLE | JS_PROP_HAS_CONFIGURABLE | JS_PROP_CONFIGURABLE
	};
	const int result {
		JS_DefineProperty( context().get(), get(), atom_e->get(), JS_UNDEFINED, getter, setter, flags )
	};

	return checkedStatus( context(), result, "Failed to define JavaScript accessor" );
}

std::expected< void, JSException > JSObject::defineGetter( const char* name, const JSFunc& getter ) const
{
	return defineAccessor( name, getter, JS_PROP_HAS_GET );
}

std::expected< void, JSException > JSObject::defineSetter( const char* name, const JSFunc& setter ) const
{
	return defineAccessor( name, setter, JS_PROP_HAS_SET );
}

void JSObject::setOpaque( void* opaque ) const
{
	JS_SetOpaque( get(), opaque );
}

} // namespace idhan::js
