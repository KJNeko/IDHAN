#pragma once

#include <expected>
#include <memory>
#include <string>

#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::js
{

class IDHANJSRuntime;

[[nodiscard]] std::expected< void, JSException > installConsole(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	const std::string& parser_name );

} // namespace idhan::js
