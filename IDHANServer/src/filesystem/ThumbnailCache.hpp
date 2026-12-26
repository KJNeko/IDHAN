#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>

#include "idhan/runtime/Task.hpp"

namespace idhan::filesystem
{
struct ThumbnailCacheUsage
{
	std::size_t entries {};
	std::uint64_t used_bytes {};
};

// Walks the directory tree. Schedule on a worker executor.
[[nodiscard]] runtime::Task< std::expected< ThumbnailCacheUsage, std::string > > measureThumbnailCache(
	std::filesystem::path path );

//! Removes recognized regular cache files only; directories and symlinks are retained.
[[nodiscard]] runtime::Task< std::expected< std::size_t, std::string > > clearThumbnailCache(
	std::filesystem::path path );
} // namespace idhan::filesystem
