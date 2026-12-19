#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "IDHANTypes.hpp"
#include "core/search/SearchStats.hpp"
#include "core/search/SearchTypes.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::httpapi::searchfetch
{
struct PredicateSource
{
	std::string joins {};
	std::string where {};
	std::string description {};
};

[[nodiscard]] std::string_view tagMappingTable( HydrusDisplayType display );

runtime::Task<> orderByRarity(
	db::DBContext& db,
	HydrusDisplayType display,
	const std::vector< TagDomainID >& domains,
	std::vector< TagID >& tags );
} // namespace idhan::httpapi::searchfetch
