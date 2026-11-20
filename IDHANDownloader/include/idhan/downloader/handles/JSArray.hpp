
#pragma once

#include <memory>

#include "JSReturn.hpp"
#include "quickjs.h"

namespace idhan::js
{

class IDHANJSRuntime;

class JSArray : public JSReturn
{
  public:

	JSArray() = delete;
	explicit JSArray( const std::shared_ptr< IDHANJSRuntime >& shared );
};

} // namespace idhan::js