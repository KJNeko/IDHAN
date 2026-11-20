#include "JSReturn.hpp"

#include <spdlog/spdlog.h>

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

JSReturn::JSReturn( const std::weak_ptr< IDHANJSRuntime >& ctx ) : m_ctx( ctx )
{}

JSReturn::JSReturn( const std::weak_ptr< IDHANJSRuntime >& ctx, const JSValue value ) : m_ctx( ctx ), m_value( value )
{}

JSReturn::JSReturn( JSReturn&& other ) noexcept : m_ctx( std::move( other.m_ctx ) ), m_value( other.release() )
{}

JSReturn::JSReturn( JSContext* ctx, JSValue value ) : m_ctx( IDHANJSRuntime::fromContext( ctx ) ), m_value( value )
{}

JSReturn& JSReturn::operator=( JSReturn&& other ) noexcept
{
	if ( this == &other )
	{
		return *this;
	}

	freeValue();

	m_ctx = std::move( other.m_ctx );
	m_value = other.release();
	return *this;
}

bool JSReturn::isBool() const
{
	return JS_IsBool( m_value );
}

bool JSReturn::isException() const
{
	return JS_IsException( m_value );
}

bool JSReturn::isUndefined() const
{
	return JS_IsUndefined( m_value );
}

bool JSReturn::isNull() const
{
	return JS_IsNull( m_value );
}

bool JSReturn::isObject() const
{
	return JS_IsObject( m_value );
}

bool JSReturn::isString() const
{
	return JS_IsString( m_value );
}

bool JSReturn::isArray() const
{
	const auto result { JS_IsArray( runtime()->context(), m_value ) };
	if ( result < 0 )
	{
		throw std::runtime_error( "Failed to check JavaScript array" );
	}

	return result != 0;
}

bool JSReturn::isFunction() const
{
	return JS_IsFunction( runtime()->context(), m_value );
}

JSReturn JSReturn::stringifyJson() const
{
	return JSReturn { m_ctx, JS_JSONStringify( runtime()->context(), m_value, JS_UNDEFINED, JS_UNDEFINED ) };
}

std::string JSReturn::toString() const
{
	const auto owner { runtime() };
	auto* ctx { owner->context() };
	std::size_t size {};
	JSStringBuffer buffer { ctx, JS_ToCStringLen( ctx, &size, m_value ) };

	if ( !buffer.get() )
	{
		throw std::runtime_error( "Failed to convert JavaScript value to string" );
	}

	return std::string { buffer.get(), size };
}

bool JSReturn::toBool()
{
	return JS_ToBool( m_ctx->context(), m_value );
}

JSReturn JSReturn::getProperty( const JSAtom prop_key ) const
{
	JSReturn property { m_ctx, JS_GetProperty( m_ctx->context(), m_value, prop_key ) };

	if ( property.isException() )
	{
		throw std::runtime_error( "Failed to read JavaScript property" );
	}

	return property;
}

JSReturn JSReturn::getProperty( const char* name ) const
{
	if ( name == nullptr )
	{
		throw std::invalid_argument( "Property name must not be null" );
	}

	JSReturn property { m_ctx, JS_GetPropertyStr( runtime()->context(), m_value, name ) };

	if ( property.isException() )
	{
		throw std::runtime_error( std::string( "Failed to read JavaScript property: " ) + name );
	}

	return property;
}

int JSReturn::setProperty( const char* name, const JSReturn& value ) const
{
	return JS_SetPropertyStr( runtime()->context(), m_value, name, value.dupValue() );
}

std::shared_ptr< IDHANJSRuntime > JSReturn::runtime() const
{
	return m_ctx;
}

JSValue JSReturn::dupValue() const
{
	return JS_DupValue( runtime()->context(), m_value );
}

JSValue JSReturn::release() noexcept
{
	return exchange( JS_UNDEFINED );
}

JSValue JSReturn::exchange( const JSValue value ) noexcept
{
	return std::exchange( m_value, value );
}

void JSReturn::freeValue() noexcept
{
	if ( JS_IsUndefined( m_value ) ) return;

	if ( !m_ctx )
	{
		throw std::runtime_error( "Context was dead before JSValue could be freed" );
	}

	JS_FreeValue( m_ctx->context(), m_value );
}

JSReturn::~JSReturn()
{
	freeValue();
}

} // namespace idhan::js