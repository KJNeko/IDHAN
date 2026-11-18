#pragma once

#include <memory>

class IDHANJSRuntime;

namespace idhan::js
{

void installURLSearchParamsBindings( const std::shared_ptr< IDHANJSRuntime >& runtime );

} // namespace idhan::js
