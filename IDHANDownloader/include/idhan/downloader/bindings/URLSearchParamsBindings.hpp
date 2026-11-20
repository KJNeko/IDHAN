#pragma once

#include <memory>

namespace idhan::js
{

class IDHANJSRuntime;

void installURLSearchParamsBindings( const std::shared_ptr< IDHANJSRuntime >& runtime );

} // namespace idhan::js
