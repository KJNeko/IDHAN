#pragma once

#include <string_view>

namespace idhan::downloader
{

inline std::string_view normalizeHostname( std::string_view hostname )
{
	if ( hostname.ends_with( '.' ) ) hostname.remove_suffix( 1 );

	return hostname;
}

} // namespace idhan::downloader
