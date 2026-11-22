#pragma once

#include "IDHANApi.hpp"
#include "idhan/downloader/handles/JSException.hpp"
#include <memory>

namespace idhan::js
{

class IDHANJSRuntime;

std::expected< std::shared_ptr< IDHANJSRuntime >, JSException > installBindings(
	std::shared_ptr< IDHANJSRuntime > ctx,
	UrlStateLookup lookup = {} );

}
