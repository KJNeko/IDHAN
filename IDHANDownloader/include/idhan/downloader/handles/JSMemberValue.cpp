#include "JSMemberValue.hpp"

#include <cassert>
#include <utility>

namespace idhan::js
{

JSMemberValue::JSMemberValue( JSMemberValue&& other ) noexcept :
  m_runtime( std::exchange( other.m_runtime, nullptr ) ),
  m_value( std::exchange( other.m_value, JS_UNDEFINED ) )
{}

JSMemberValue& JSMemberValue::operator=( JSMemberValue&& other ) noexcept
{
	if ( this == &other ) return *this;

	freeValue();
	m_runtime = std::exchange( other.m_runtime, nullptr );
	m_value = std::exchange( other.m_value, JS_UNDEFINED );

	return *this;
}

JSMemberValue::JSMemberValue( const JSValueHandle& value )
{
	if ( !value.context() || value.isUndefined() ) return;

	m_runtime = JS_GetRuntime( value.context().get() );
	m_value = JS_DupValue( value.context().get(), value.get() );
}

JSMemberValue::~JSMemberValue()
{
	freeValue();
}

JSValueConst JSMemberValue::get() const noexcept
{
	return m_value;
}

JSValueHandle JSMemberValue::duplicate( JSContext* context ) const
{
	return JSValueHandle::duplicateOf( context, m_value );
}

void JSMemberValue::mark( JSRuntime* runtime, JS_MarkFunc* mark_func ) const
{
	if ( m_runtime == nullptr || JS_IsUndefined( m_value ) ) return;

	assert( runtime == m_runtime );
	JS_MarkValue( runtime, m_value, mark_func );
}

void JSMemberValue::freeValue() noexcept
{
	if ( m_runtime == nullptr || JS_IsUndefined( m_value ) ) return;

	JS_FreeValueRT( m_runtime, m_value );
	m_runtime = nullptr;
	m_value = JS_UNDEFINED;
}

} // namespace idhan::js