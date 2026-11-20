#include "JSObject.hpp"

#include "idhan/downloader/IDHANJSRuntime.hpp"

namespace idhan::js
{

JSObject::JSObject( const JSReturn& value ) :
  JSReturn( value.m_ctx, JS_NewObjectProto( value.m_ctx->context(), value.m_value ) )
{}

} // namespace idhan::js