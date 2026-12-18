#pragma once

#include "IDHANTypes.hpp"
#include "db/LookupCaches.hpp"
#include "idhan/LRUSet.hpp"

namespace idhan::caching
{

// Only committed records are safe to share across requests. Missing IDs can appear later.
inline LRUSet< RecordID >& recordExistsCache()
{
	static LRUSet< RecordID > ids { db::cache::budget( "record_exists_kb", 65536 ) };
	return ids;
}

} // namespace idhan::caching
