#pragma once
#include <memory>

namespace idhan::js
{

class IDHANJSRuntime;

std::shared_ptr< IDHANJSRuntime > installBindings( std::shared_ptr< IDHANJSRuntime > ctx );

}