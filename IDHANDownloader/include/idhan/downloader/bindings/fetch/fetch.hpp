#pragma once
#include <memory>

class IDHANJSRuntime;

namespace idhan::js::fetch
{

void installBindings( std::shared_ptr< IDHANJSRuntime > ctx );

}