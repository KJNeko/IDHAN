#pragma once
#include "JSReturn.hpp"
#include "quickjs.h"

namespace idhan::js
{

class JSObject : public JSReturn
{
  public:

	explicit JSObject( const JSReturn& value );
};

} // namespace idhan::js
