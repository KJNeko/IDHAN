#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace idhan
{

[[nodiscard]] inline std::string formatBytes( const std::uint64_t bytes )
{
	static constexpr std::array< std::string_view, 5 > units { { "B", "KiB", "MiB", "GiB", "TiB" } };
	double value { static_cast< double >( bytes ) };
	std::size_t unit {};
	for ( ; unit + 1 < units.size(); ++unit )
	{
		if ( value < 1024.0 ) break;

		value /= 1024.0;
	}

	if ( unit == 0 ) return std::format( "{} B", bytes );

	return std::format( "{:.1f} {}", value, units[ unit ] );
}

} // namespace idhan
