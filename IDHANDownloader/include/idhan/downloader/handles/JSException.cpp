#include "JSException.hpp"

#include <optional>
#include <string>

#include "JSObject.hpp"

namespace idhan::js
{

JSException::JSException( JSValueHandle value, const char* operation ) :
  m_value( std::move( value ) ),
  m_message( operation ? operation : "" )
{}

JSException::JSException( const char* message ) : m_message( message )
{}

JSException JSException::take( const std::shared_ptr< JSContext >& context, const char* operation )
{
	if ( !context ) return JSException { operation ? operation : "JavaScript exception has no context" };

	return JSException { JSValueHandle { context, JS_GetException( context.get() ) }, operation };
}

JSException JSException::typeError( const std::shared_ptr< JSContext >& context, const char* message )
{
	if ( !context ) return JSException { message };

	JS_ThrowTypeError( context.get(), "%s", message );
	return take( context );
}

JSValueHandle JSException::intoValue( const std::shared_ptr< JSContext >& context ) &&
{
	if ( m_value.context() )
	{
		if ( JS_GetRuntime( context.get() ) == JS_GetRuntime( m_value.context().get() ) ) return std::move( m_value );

		JS_ThrowInternalError( context.get(), "JavaScript exception belongs to another runtime" );
		return { context, JS_GetException( context.get() ) };
	}

	JS_ThrowInternalError( context.get(), "%s", m_message.c_str() );
	return { context, JS_GetException( context.get() ) };
}

JSValue JSException::raise( JSContext* context ) &&
{
	if ( m_value.context() )
	{
		if ( JS_GetRuntime( context ) != JS_GetRuntime( m_value.context().get() ) )
		{
			return JS_ThrowInternalError( context, "JavaScript exception belongs to another runtime" );
		}

		return JS_Throw( context, m_value.release() );
	}

	return JS_ThrowInternalError( context, "%s", m_message.c_str() );
}

static std::optional< std::string > stackText( const JSValueHandle& value )
{
	if ( !value.isObject() ) return std::nullopt;

	auto stack_e { JSObject::fromValue( value.duplicate() )
	                   .and_then( []( JSObject object ) { return object.getProperty( "stack" ); } ) };

	if ( !stack_e.has_value() ) return std::nullopt;

	const auto& stack { *stack_e };

	if ( !stack.isString() ) return std::nullopt;

	auto text_e { stack.toString() };

	if ( !text_e.has_value() ) return std::nullopt;

	return std::move( *text_e );
}

static std::string describeValue( const JSValueHandle& value, const std::string& prefix )
{
	auto message { value.toString().value_or( "Failed to format JavaScript exception" ) };

	if ( !prefix.empty() ) message = prefix + ": " + message;

	const auto stack { stackText( value ) };

	if ( stack.has_value() ) message += "\n" + *stack;

	return message;
}

std::string JSException::describe() const
{
	if ( !m_value.context() ) return m_message;

	return describeValue( m_value, m_message );
}

} // namespace idhan::js
