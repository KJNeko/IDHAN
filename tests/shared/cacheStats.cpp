#include <gtest/gtest.h>

#include "IDHANTypes.hpp"
#include "idhan/LRUCache.hpp"
#include "idhan/LRUSet.hpp"

namespace idhan::tests
{

TEST( CacheStats, CountsLookupsSeparatelyFromWritesAndInvalidations )
{
	LRUCache< int, int > cache { 1 };
	EXPECT_FALSE( cache.stats().counters.hitRate() );
	cache.insert( 1, 10 );
	cache.insert( 1, 20 );
	EXPECT_EQ( cache.lookup( 1 ), 20 );
	cache.insert( 2, 30 );
	EXPECT_FALSE( cache.lookup( 1 ) );
	const auto generation { cache.generation() };
	cache.erase( 2 );
	cache.insert( 2, 40, generation );

	const auto stats { cache.stats() };
	EXPECT_EQ( stats.entries, 0u );
	EXPECT_EQ( stats.used, 0u );
	EXPECT_EQ( stats.counters.insertions, 2u );
	EXPECT_EQ( stats.counters.evictions, 1u );
	EXPECT_EQ( stats.counters.hits, 1u );
	EXPECT_EQ( stats.counters.misses, 1u );
	EXPECT_EQ( stats.counters.hitRate(), 0.5 );
}

TEST( CacheStats, CountsIndividualIdsAndOnlyEvictsFromFullBuckets )
{
	caching::LRUSet< RecordID > cache { 16 * sizeof( RecordID ) };
	EXPECT_EQ( cache.stats().allocated_bytes, 0u );
	for ( RecordID id = 1; id <= 17; ++id ) cache.insert( id );
	cache.insert( 17 );
	std::vector< RecordID > ids { 1, 17, 17, 18 };
	cache.removeKnown( ids );
	const auto stats { cache.stats() };
	EXPECT_EQ( stats.entries, 16u );
	EXPECT_EQ( stats.used, stats.capacity );
	EXPECT_EQ( stats.counters.insertions, 17u );
	EXPECT_EQ( stats.counters.evictions, 1u );
	EXPECT_EQ( stats.counters.hits, 2u );
	EXPECT_EQ( stats.counters.misses, 2u );
	EXPECT_EQ( stats.counters.hitRate(), 0.5 );
}
} // namespace idhan::tests
