#include "JSArray.hpp"

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "quickjs.h"

namespace idhan::js
{

JSArray::JSArray( const std::shared_ptr< IDHANJSRuntime >& shared ) :
  JSReturn( shared, JS_NewArray( shared->context() ) )
{
	if ( isException() ) throw std::runtime_error( "Failed to create JS array" );
}

} // namespace idhan::js