#include "JSArray.hpp"

#include <stdexcept>
#include <utility>

namespace idhan::js
{

JSArray::JSArray( JSValueHandle value ) : JSObject( std::move( value ) )
{}

std::expected< JSArray, JSException > JSArray::fromValue( JSValueHandle value )
{
	if ( value.isException() ) return std::unexpected { JSException::take( value.context() ) };

	auto array_e { value.isArray() };

	if ( !array_e.has_value() ) return std::unexpected { std::move( array_e.error() ) };

	if ( !*array_e )
		return std::unexpected { JSException::typeError( value.context(), "Expected a JavaScript array" ) };

	return JSArray { std::move( value ) };
}

std::expected< JSArray, JSException > JSArray::create( const std::shared_ptr< JSContext >& context )
{
	if ( !context ) return std::unexpected { JSException { "JavaScript array requires a context" } };

	return checked( context, JS_NewArray( context.get() ) ).and_then( JSArray::fromValue );
}

std::expected< std::uint32_t, JSException > JSArray::length() const
{
	auto length_e { getProperty( "length" ) };
	if ( !length_e.has_value() ) return std::unexpected { std::move( length_e.error() ) };

	std::uint32_t length {};
	if ( JS_ToUint32( context().get(), &length, length_e->get() ) < 0 )
		return std::unexpected { JSException::take( context() ) };

	return length;
}

std::expected< JSValueHandle, JSException > JSArray::getElement( std::uint32_t index ) const
{
	return checked( context(), JS_GetPropertyUint32( context().get(), get(), index ) );
}

std::expected< void, JSException > JSArray::setElement( std::uint32_t index, const JSValueHandle& value ) const
{
	auto runtime_e { requireSameRuntime( value ) };

	if ( !runtime_e.has_value() ) return std::unexpected { std::move( runtime_e.error() ) };

	return checkedStatus(
		context(),
		JS_SetPropertyUint32( context().get(), get(), index, value.dupValue() ),
		"Failed to set JavaScript array element" );
}

} // namespace idhan::js
