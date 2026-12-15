#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/http/response/Response.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::httpapi
{

template < typename ID >
void deduplicateIds( std::vector< ID >& ids )
{
	std::ranges::sort( ids );
	const auto duplicates { std::ranges::unique( ids ) };
	ids.erase( duplicates.begin(), duplicates.end() );
}

[[nodiscard]] runtime::Task< std::expected< void, http::Response > > validateRecordIds(
	std::vector< RecordID > record_ids,
	db::DBContext& db );

} // namespace idhan::httpapi
