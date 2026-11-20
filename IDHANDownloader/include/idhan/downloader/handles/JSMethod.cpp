
#include "JSMethod.hpp"

#include <stdexcept>
#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"

namespace idhan::js
{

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
