#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "idhan/runtime/Task.hpp"

class ParserRegistry;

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

void setUrlClassRegistry( std::shared_ptr< ParserRegistry > registry );
[[nodiscard]] std::shared_ptr< ParserRegistry > urlClassRegistry();
[[nodiscard]] std::expected< std::string, UrlNormalizationError > canonicalizeUrl(
	std::string_view url,
	const std::shared_ptr< ParserRegistry >& registry );
[[nodiscard]] std::expected< std::string, UrlNormalizationError > canonicalizeUrl( std::string_view url );
[[nodiscard]] std::string logSafeUrlSpelling( std::string_view url );

//! URLs stored or looked up in the urls table must come from here.
[[nodiscard]] runtime::Task< std::expected< std::vector< std::string >, UrlNormalizationError > > canonicalizeUrls(
	std::vector< std::string > urls );

//! Include the submitted, canonical, and legacy normalized forms for pre-existing rows.
[[nodiscard]] std::vector< std::string > urlSpellings( std::string_view url );
[[nodiscard]] runtime::Task< std::expected< std::vector< std::string >, UrlNormalizationError > > urlSpellings(
	std::vector< std::string > urls );

} // namespace idhan::helpers
