#pragma once

#include <chrono>
#include <cstdint>

namespace idhan
{

[[nodiscard]] inline std::int64_t millisecondsSince( const std::chrono::steady_clock::time_point start )
{
	return std::chrono::duration_cast< std::chrono::milliseconds >( std::chrono::steady_clock::now() - start ).count();
}

} // namespace idhan
