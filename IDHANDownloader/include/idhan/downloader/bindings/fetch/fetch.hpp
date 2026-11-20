#pragma once

#include "idhan/downloader/handles/JSException.hpp"
#include <memory>

namespace idhan::js
{
class IDHANJSRuntime;
}

namespace idhan::js::fetch
{

std::expected< void, JSException > installBindings( std::shared_ptr< IDHANJSRuntime > ctx );

}