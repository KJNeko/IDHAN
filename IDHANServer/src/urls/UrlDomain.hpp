#pragma once

#include <string>
#include <string_view>

#include "idhan/downloader/url/Url.hpp"

namespace idhan::helpers
{

//! Returns the bare hostname, or an empty domain for URLs without a host.
[[nodiscard]] inline std::string extractDomain( const std::string_view url )
{
	const auto parsed { downloader::parseUrl( url ) };
	if ( !parsed ) return {};

	auto hostname { parsed->get_hostname() };
	if ( hostname.starts_with( '[' ) && hostname.ends_with( ']' ) )
		hostname = hostname.substr( 1, hostname.size() - 2 );

	return std::string { hostname };
}

} // namespace idhan::helpers
