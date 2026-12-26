#pragma once

#include <memory>

#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::js
{

class IDHANJSRuntime;

std::expected< void, JSException > installURLSearchParamsBindings( const std::shared_ptr< IDHANJSRuntime >& runtime );

} // namespace idhan::js
