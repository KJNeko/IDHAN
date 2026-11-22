#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "idhan/runtime/Task.hpp"

namespace idhan::helpers
{

struct UrlNormalizationError
{
	std::string message {};
};

[[nodiscard]] inline std::uint16_t httpStatus( const UrlNormalizationError& )
{
	return 400;
}

[[nodiscard]] std::expected< std::string, UrlNormalizationError > normalizeUrlSync( std::string_view url );

//! URLs stored or looked up in the urls table must come from here.
[[nodiscard]] runtime::Task< std::expected< std::vector< std::string >, UrlNormalizationError > > normalizeUrls(
	std::vector< std::string > urls );

[[nodiscard]] runtime::Task< std::expected< std::string, UrlNormalizationError > > normalizeUrl( std::string url );

//! Each URL as submitted plus its normalized form, for removing rows stored before they were normalized.
//! Invalid URLs are kept as submitted instead of failing.
[[nodiscard]] runtime::Task< std::expected< std::vector< std::string >, UrlNormalizationError > > urlSpellings(
	std::vector< std::string > urls );

} // namespace idhan::helpers
