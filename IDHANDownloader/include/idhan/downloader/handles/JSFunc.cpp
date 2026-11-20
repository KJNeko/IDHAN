
#include "JSFunc.hpp"

#include <stdexcept>
#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"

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

} // namespace idhan::js
