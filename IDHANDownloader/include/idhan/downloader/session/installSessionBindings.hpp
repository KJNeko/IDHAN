#pragma once

#include <expected>
#include <memory>

#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::js
{
class IDHANJSRuntime;
}

namespace idhan::downloader
{

std::expected< void, js::JSException > installSessionBindings( const std::shared_ptr< js::IDHANJSRuntime >& runtime );

}
