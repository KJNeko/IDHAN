
#include "JSFunc.hpp"

#include "IDHANJSRuntime.hpp"

namespace idhan::js
{

JSFunc::JSFunc( JSReturn handle ) : m_handle( std::move( handle ) )
{
	if ( !m_handle.isFunction() ) throw std::runtime_error( "JSFunc::JSFunc: handle is not a function" );
}

JSFunc::JSFunc( JSContext* ctx, JSValue handle ) : JSFunc( IDHANJSRuntime::fromContext( ctx )->wrap( handle ) )
{}

JSReturn JSFunc::call( const int argc, JSValue* argv ) const
{
	const auto result { JS_Call( m_handle.m_ctx->context(), m_handle.m_value, JS_UNDEFINED, argc, argv ) };

	return JSReturn { m_handle.m_ctx, result };
}

JSMethod::JSMethod( JSReturn this_handle, JSReturn handle ) :
  m_this_handle( std::move( this_handle ) ),
  m_handle( std::move( handle ) )
{}

JSMethod::JSMethod( JSContext* ctx, const JSValue this_handle, const JSValue method ) :
  JSMethod(
	  IDHANJSRuntime::fromContext( ctx )->wrap( this_handle ),
	  IDHANJSRuntime::fromContext( ctx )->wrap( method ) )
{
	if ( !m_handle.isFunction() ) throw std::runtime_error( "JSMethod::JSMethod: handle is not a function" );
}

JSReturn JSMethod::call( const int argc, JSValue* argv ) const
{
	const auto result { JS_Call( m_handle.m_ctx->context(), m_handle.m_value, m_this_handle.m_value, argc, argv ) };

	return JSReturn { m_handle.m_ctx, result };
}

} // namespace idhan::js
