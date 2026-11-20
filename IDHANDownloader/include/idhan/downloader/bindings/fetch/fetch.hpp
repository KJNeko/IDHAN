#pragma once
#include <memory>

namespace idhan::js
{
class IDHANJSRuntime;
}

namespace idhan::js::fetch
{

void installBindings( std::shared_ptr< IDHANJSRuntime > ctx );

}