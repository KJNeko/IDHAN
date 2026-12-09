#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace idhan::downloader
{

//! Mirrors the database UrlType enum. `file` is reserved for URLs that directly produce a file.
enum class URLType
{
	unknown,
	file,
	post,
	gallery
};

[[nodiscard]] constexpr std::string_view toString( const URLType type )
{
	switch ( type )
	{
		case URLType::file:
			return "file";
		case URLType::post:
			return "post";
		case URLType::gallery:
			return "gallery";
		case URLType::unknown:
			break;
	}

	return "unknown";
}

[[nodiscard]] constexpr std::optional< URLType > parseURLType( const std::string_view name )
{
	if ( name == "file" ) return URLType::file;
	if ( name == "post" ) return URLType::post;
	if ( name == "gallery" ) return URLType::gallery;
	if ( name == "unknown" ) return URLType::unknown;

	return std::nullopt;
}

struct URLIdentity
{
	std::string normalized;
	std::string canonical_url;
	std::string parser {};
	std::string url_class {};
	std::string origin {};
	URLType type { URLType::unknown };
};

} // namespace idhan::downloader
