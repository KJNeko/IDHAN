#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace idhan::caching
{

struct CacheCounters
{
	std::uint64_t hits {};
	std::uint64_t misses {};
	std::uint64_t insertions {};
	std::uint64_t evictions {};

	[[nodiscard]] std::optional< double > hitRate() const
	{
		if ( hits == 0 && misses == 0 ) return std::nullopt;
		return static_cast< double >( hits ) / ( static_cast< double >( hits ) + static_cast< double >( misses ) );
	}
};

// Used and capacity are in the cache's cost units (bytes for server caches).
struct CacheStats
{
	std::size_t entries;
	std::size_t used;
	std::size_t capacity;
	CacheCounters counters;
	std::optional< std::size_t > allocated_bytes {};
};

} // namespace idhan::caching
