#include "IDHANJSRuntime.hpp"

#include <new>
#include <stdexcept>

#include "JSReturn.hpp"

IDHANJSRuntime::IDHANJSRuntime() : m_runtime( JS_NewRuntime() )
{
	if ( !m_runtime )
	{
		throw std::bad_alloc {};
	}

	m_context.reset( JS_NewContext( m_runtime.get() ) );

	if ( !m_context )
	{
		throw std::bad_alloc {};
	}

	JS_SetContextOpaque( m_context.get(), this );
}

std::shared_ptr< IDHANJSRuntime > IDHANJSRuntime::fromContext( JSContext* context )
{
	if ( context == nullptr ) return {};

	auto* owner { static_cast< IDHANJSRuntime* >( JS_GetContextOpaque( context ) ) };

	if ( owner == nullptr ) return {};

	return owner->weak_from_this().lock();
}

JSContext* IDHANJSRuntime::context() const noexcept
{
	return m_context.get();
}

JSRuntime* IDHANJSRuntime::runtime() const noexcept
{
	return m_runtime.get();
}

JSReturn IDHANJSRuntime::checkedResult( JSValue value, const char* message )
{
	if ( JS_IsException( value ) )
	{
		throw std::runtime_error( message );
	}

	return { shared_from_this(), value };
}

JSReturn IDHANJSRuntime::newObject()
{
	return checkedResult( JS_NewObject( context() ), "Failed to create new JS object" );
}

JSReturn IDHANJSRuntime::newObject( const JSReturn& prototype )
{
	return checkedResult(
		JS_NewObjectProto( context(), prototype.m_value ), "Failed to create JS object with prototype" );
}

JSReturn IDHANJSRuntime::newArray()
{
	return checkedResult( JS_NewArray( context() ), "Failed to create JS array" );
}

JSReturn IDHANJSRuntime::newObjectProtoClass( JSValueConst prototype, JSClassID class_id )
{
	return checkedResult(
		JS_NewObjectProtoClass( context(), prototype, class_id ), "Failed to create JS class object" );
}

void IDHANJSRuntime::setOpaque( const JSReturn& object, void* opaque ) const
{
	JS_SetOpaque( object.m_value, opaque );
}

JSReturn IDHANJSRuntime::getProperty( const JSReturn& object, JSAtom atom )
{
	return checkedResult( JS_GetProperty( context(), object.m_value, atom ), "Failed to read JS property" );
}

JSReturn IDHANJSRuntime::getProperty( const JSReturn& object, const char* name )
{
	return checkedResult( JS_GetPropertyStr( context(), object.m_value, name ), "Failed to read JS property" );
}

JSReturn IDHANJSRuntime::getPrototype( const JSReturn& object )
{
	return checkedResult( JS_GetPrototype( context(), object.m_value ), "Failed to read JS prototype" );
}

JSReturn IDHANJSRuntime::getClassProto( JSClassID class_id )
{
	return checkedResult( JS_GetClassProto( context(), class_id ), "Failed to read JS class prototype" );
}

JSAtom IDHANJSRuntime::toAtom( const JSReturn& value )
{
	const auto atom { JS_ValueToAtom( context(), value.m_value ) };

	if ( atom == JS_ATOM_NULL ) throw std::runtime_error( "Failed to create JS atom" );

	return atom;
}

JSAtom IDHANJSRuntime::duplicateAtom( JSAtom atom ) const
{
	return JS_DupAtom( context(), atom );
}

void IDHANJSRuntime::defineProperty( const JSReturn& object, JSAtom atom, const JSReturn& value, int flags )
{
	if ( JS_DefinePropertyValue( context(), object.m_value, atom, value.dupValue(), flags ) <= 0 )
	{
		throw std::runtime_error( "Failed to define JS property" );
	}
}

void IDHANJSRuntime::defineProperty( const JSReturn& object, const char* name, const JSReturn& value, int flags )
{
	if ( JS_DefinePropertyValueStr( context(), object.m_value, name, value.dupValue(), flags ) <= 0 )
	{
		throw std::runtime_error( "Failed to define JS property" );
	}
}

void IDHANJSRuntime::defineMethod( const JSReturn& object, const char* name, JSCFunction* callback, int argument_count )
{
	auto function { createFunction( name, callback, argument_count ) };
	defineProperty( object, name, function );
}

void IDHANJSRuntime::defineTag( const JSReturn& object, JSAtom tag_atom, const char* tag )
{
	auto text { checkedResult( JS_NewString( context(), tag ), "Failed to create JS type tag" ) };
	defineProperty( object, tag_atom, text, JS_PROP_CONFIGURABLE );
}

void IDHANJSRuntime::defineAccessor(
	const JSReturn& object,
	const char* name,
	JSValueConst getter,
	JSValueConst setter,
	int accessor_flag )
{
	const auto atom { JS_NewAtom( context(), name ) };

	if ( atom == JS_ATOM_NULL ) throw std::runtime_error( "Failed to create JS accessor atom" );

	const int flags {
		accessor_flag | JS_PROP_HAS_ENUMERABLE | JS_PROP_ENUMERABLE | JS_PROP_HAS_CONFIGURABLE | JS_PROP_CONFIGURABLE
	};
	const auto result { JS_DefineProperty( context(), object.m_value, atom, JS_UNDEFINED, getter, setter, flags ) };
	JS_FreeAtom( context(), atom );

	if ( result <= 0 ) throw std::runtime_error( "Failed to define JS accessor" );
}

void IDHANJSRuntime::defineGetter( const JSReturn& object, const char* name, const JSReturn& getter )
{
	defineAccessor( object, name, getter.m_value, JS_UNDEFINED, JS_PROP_HAS_GET );
}

void IDHANJSRuntime::defineSetter( const JSReturn& object, const char* name, const JSReturn& setter )
{
	defineAccessor( object, name, JS_UNDEFINED, setter.m_value, JS_PROP_HAS_SET );
}

JSReturn IDHANJSRuntime::call(
	const JSReturn& function,
	const JSReturn& receiver,
	int argument_count,
	JSValueConst* arguments )
{
	return checkedResult(
		JS_Call( context(), function.m_value, receiver.m_value, argument_count, arguments ),
		"Failed to call JS function" );
}

JSReturn IDHANJSRuntime::createIteratorPrototype( JSAtom iterator_atom )
{
	auto array { newArray() };
	auto iterator_method { getProperty( array, iterator_atom ) };
	auto iterator { call( iterator_method, array ) };
	auto array_iterator_prototype { getPrototype( iterator ) };
	auto iterator_prototype { getPrototype( array_iterator_prototype ) };
	return newObject( iterator_prototype );
}

bool IDHANJSRuntime::isRegisteredClass( const JSClassID class_id ) const
{
	return JS_IsRegisteredClass( runtime(), class_id );
}

int IDHANJSRuntime::newClass( const JSClassID class_id, const JSClassDef* definition ) const
{
	return JS_NewClass( runtime(), class_id, definition );
}

void IDHANJSRuntime::setClassProto( const JSClassID class_id, const JSReturn& proto ) const
{
	return setClassProto( class_id, proto.dupValue() );
}

void IDHANJSRuntime::setClassProto( const JSClassID class_id, const JSValue proto ) const
{
	return JS_SetClassProto( context(), class_id, proto );
}

JSReturn IDHANJSRuntime::createConstructor( const char* name, JSCFunction* callback, const int arg_count )
{
	JSValue constructor { JS_NewCFunction2( context(), callback, name, arg_count, JS_CFUNC_constructor, 0 ) };

	if ( JS_IsException( constructor ) ) throw std::runtime_error( "Failed to create new JS constructor" );

	return { shared_from_this(), constructor };
}

JSReturn IDHANJSRuntime::createFunction( const char* name, JSCFunction* callback, int argument_count )
{
	JSValue function { JS_NewCFunction( context(), callback, name, argument_count ) };

	if ( JS_IsException( function ) ) throw std::runtime_error( "Failed to create new JS function" );

	return JSReturn { shared_from_this(), function };
}

JSReturn IDHANJSRuntime::getGlobalObject()
{
	return checkedResult( JS_GetGlobalObject( context() ), "Failed to get global object" );
}

void IDHANJSRuntime::setConstructor( const JSReturn& constructor, const JSReturn& proto ) const
{
	if ( JS_SetConstructor( context(), constructor.m_value, proto.m_value ) < 0 )
	{
		throw std::runtime_error( "Failed to link JS constructor and prototype" );
	}
}
