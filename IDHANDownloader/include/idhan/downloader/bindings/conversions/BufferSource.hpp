#pragma once

#include <cstddef>
#include <expected>
#include <optional>
#include <vector>

#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::js
{

std::expected< std::optional< std::vector< std::byte > >, JSException > bufferSourceBytes( const JSValueHandle& value );

} // namespace idhan::js
