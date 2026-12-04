#include "JSValueHandle.hpp"

#include <cassert>
#include <stdexcept>
#include <string>
#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"

namespace idhan::js
{
class JSStringBuffer
{
	JSContext* m_context;
	const char* m_buffer;

  public:

	JSStringBuffer( JSContext* context, const char* buffer ) : m_context { context }, m_buffer { buffer } {}

	JSStringBuffer( const JSStringBuffer& ) = delete;
	JSStringBuffer& operator=( const JSStringBuffer& ) = delete;

	~JSStringBuffer()
	{
		if ( m_buffer ) JS_FreeCString( m_context, m_buffer );
	}

	[[nodiscard]] const char* get() const { return m_buffer; }
};

JSValueHandle::JSValueHandle( const std::shared_ptr< IDHANJSRuntime >& runtime ) :
  JSValueHandle( runtime->sharedContext() )
{}

JSValueHandle::JSValueHandle( const std::shared_ptr< IDHANJSRuntime >& runtime, const JSValue value ) :
  JSValueHandle( runtime->sharedContext(), value )
{}

JSValueHandle::JSValueHandle( std::shared_ptr< JSContext > ctx ) : m_context( std::move( ctx ) )
{}

JSValueHandle::JSValueHandle( std::shared_ptr< JSContext > ctx, const JSValue value ) :
  JSValueHandle( std::move( ctx ) )
{
	m_value = value;
}

JSValueHandle::JSValueHandle( JSValueHandle&& other ) noexcept :
  m_context( std::move( other.m_context ) ),
  m_value( other.release() )
{}

JSValueHandle::JSValueHandle( JSContext* ctx, JSValue value ) :
  JSValueHandle( IDHANJSRuntime::fromContext( ctx )->sharedContext(), value )
{}

JSValueHandle& JSValueHandle::operator=( JSValueHandle&& other ) noexcept
{
	if ( this == &other )
	{
		return *this;
	}

	freeValue();

	m_context = std::move( other.m_context );
	m_value = other.release();
	return *this;
}

bool JSValueHandle::isBool() const
{
	return JS_IsBool( m_value );
}

bool JSValueHandle::isException() const
{
	return JS_IsException( m_value );
}

bool JSValueHandle::isUndefined() const
{
	return JS_IsUndefined( m_value );
}

bool JSValueHandle::isNull() const
{
	return JS_IsNull( m_value );
}

bool JSValueHandle::isNullish() const
{
	return isUndefined() || isNull();
}

bool JSValueHandle::isObject() const
{
	return JS_IsObject( m_value );
}

bool JSValueHandle::isString() const
{
	return JS_IsString( m_value );
}

std::expected< bool, JSException > JSValueHandle::isArray() const
{
	if ( !isObject() ) return false;

	const auto result { JS_IsArray( m_context.get(), m_value ) };

	if ( result < 0 )
	{
		return std::unexpected { JSException::take( m_context ) };
	}

	return result != 0;
}

bool JSValueHandle::isFunction() const
{
	return JS_IsFunction( m_context.get(), m_value );
}

std::expected< JSValueHandle, JSException > JSValueHandle::stringifyJson() const
{
	if ( !m_context ) return std::unexpected { JSException { "JavaScript value has no context" } };

	return checked( m_context, JS_JSONStringify( m_context.get(), m_value, JS_UNDEFINED, JS_UNDEFINED ) );
}

std::expected< std::string, JSException > JSValueHandle::toString() const
{
	if ( !m_context ) return std::unexpected { JSException { "JavaScript value has no context" } };

	auto* ctx { m_context.get() };
	std::size_t size {};
	JSStringBuffer buffer { ctx, JS_ToCStringLen( ctx, &size, m_value ) };

	if ( !buffer.get() )
	{
		return std::unexpected { JSException::take( m_context ) };
	}

	return std::string { buffer.get(), size };
}

bool JSValueHandle::toBool() const
{
	return JS_ToBool( m_context.get(), m_value );
}

std::expected< JSValueHandle, JSException > JSValueHandle::checked(
	const std::shared_ptr< JSContext >& context,
	JSValue value )
{
	if ( JS_IsException( value ) ) return std::unexpected { JSException::take( context ) };

	return JSValueHandle { context, value };
}

std::expected< void, JSException > JSValueHandle::checkedStatus(
	const std::shared_ptr< JSContext >& context,
	int status,
	const char* message )
{
	if ( status < 0 ) return std::unexpected { JSException::take( context ) };

	if ( status == 0 ) return std::unexpected { JSException::typeError( context, message ) };

	return {};
}

std::expected< void, JSException > JSValueHandle::requireSameRuntime( const JSValueHandle& value ) const
{
	if ( !m_context ) return std::unexpected { JSException { "JavaScript handle has no context" } };

	if ( !value.context() ) return std::unexpected { JSException { "JavaScript value has no context" } };

	if ( JS_GetRuntime( m_context.get() ) != JS_GetRuntime( value.context().get() ) )
	{
		return std::unexpected {
			JSException::typeError( m_context, "JavaScript values belong to different runtimes" )
		};
	}

	return {};
}

const std::shared_ptr< JSContext >& JSValueHandle::context() const noexcept
{
	return m_context;
}

JSValueConst JSValueHandle::get() const noexcept
{
	return m_value;
}

JSValueHandle JSValueHandle::duplicateOf( JSContext* context, JSValueConst value )
{
	return { context, JS_DupValue( context, value ) };
}

std::expected< JSValueHandle, JSException > JSValueHandle::fromString(
	const std::shared_ptr< JSContext >& context,
	const std::string_view text )
{
	if ( !context ) return std::unexpected { JSException { "JavaScript string requires a context" } };

	return checked( context, JS_NewStringLen( context.get(), text.data(), text.size() ) );
}

JSValueHandle JSValueHandle::duplicate() const
{
	return { m_context, dupValue() };
}

JSValue JSValueHandle::dupValue() const
{
	return JS_DupValue( m_context.get(), m_value );
}

JSValue JSValueHandle::release() noexcept
{
	return std::exchange( m_value, JS_UNDEFINED );
}

void JSValueHandle::freeValue() const noexcept
{
	if ( JS_IsUndefined( m_value ) ) return;

	assert( m_context );

	JS_FreeValue( m_context.get(), m_value );
}

JSValueHandle::~JSValueHandle()
{
	freeValue();
}

} // namespace idhan::js