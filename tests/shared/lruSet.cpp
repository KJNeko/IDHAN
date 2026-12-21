#include "idhan/LRUSet.hpp"

#include <gtest/gtest.h>

#include "IDHANTypes.hpp"

namespace idhan::tests
{

TEST( LRUSet, DistinguishesIdsWithMatchingLowBits )
{
	caching::LRUSet< RecordID > cache { 16 * sizeof( RecordID ) };
	constexpr RecordID wide_id { 4'294'967'297 };

	cache.insert( wide_id );
	EXPECT_FALSE( cache.contains( 1 ) );
	cache.insert( 1 );
	EXPECT_TRUE( cache.contains( wide_id ) );
	EXPECT_TRUE( cache.contains( 1 ) );
}

TEST( LRUSet, HitsRefreshRecencyAndDuplicateInsertsDoNotConsumeSlots )
{
	caching::LRUSet< RecordID > cache { 16 * sizeof( RecordID ) };
	for ( RecordID id = 1; id <= 16; ++id ) cache.insert( id );

	EXPECT_TRUE( cache.contains( 1 ) );
	cache.insert( 2 );
	cache.insert( 17 );

	EXPECT_FALSE( cache.contains( 3 ) );
	EXPECT_TRUE( cache.contains( 1 ) );
	EXPECT_TRUE( cache.contains( 2 ) );
	for ( RecordID id = 4; id <= 17; ++id ) EXPECT_TRUE( cache.contains( id ) );
}

TEST( LRUSet, BatchFilteringPreservesMissesUntilConfirmed )
{
	caching::LRUSet< RecordID > cache { 1024 };
	const std::vector< RecordID > known { 1, 4, 0, -1 };
	cache.insertAll( known );
	EXPECT_FALSE( cache.contains( 0 ) );
	EXPECT_FALSE( cache.contains( -1 ) );

	std::vector< RecordID > ids { 4, 3, 1, 2, 3, 1 };
	cache.removeKnown( ids );
	EXPECT_EQ( ids, ( std::vector< RecordID > { 3, 2, 3 } ) );
	EXPECT_FALSE( cache.contains( 3 ) );

	cache.insertAll( ids );
	cache.removeKnown( ids );
	EXPECT_TRUE( ids.empty() );
}

TEST( LRUSet, ZeroBudgetDisablesCaching )
{
	caching::LRUSet< RecordID > cache { 0 };
	std::vector< RecordID > ids { 1, 2 };
	cache.insert( 1 );
	cache.insertAll( ids );
	cache.removeKnown( ids );
	EXPECT_EQ( ids.size(), 2u );
	EXPECT_FALSE( cache.contains( 1 ) );
}

} // namespace idhan::tests
