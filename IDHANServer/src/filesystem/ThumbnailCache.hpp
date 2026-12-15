#pragma once

#include <expected>
#include <filesystem>
#include <string>

#include "idhan/runtime/Task.hpp"

namespace idhan::filesystem
{
//! Removes recognized regular cache files only; directories and symlinks are retained.
[[nodiscard]] runtime::Task< std::expected< std::size_t, std::string > > clearThumbnailCache(
	std::filesystem::path path );
} // namespace idhan::filesystem
