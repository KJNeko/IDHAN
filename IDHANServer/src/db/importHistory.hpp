#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "idhan/runtime/Task.hpp"

namespace idhan::db
{
class DBContext;

struct ImportHistoryDay
{
	std::string day;
	std::int64_t imported;
	std::int64_t imported_size;
	std::int64_t deleted;
	std::int64_t total;
	std::int64_t total_size;
};

[[nodiscard]] runtime::Task< std::vector< ImportHistoryDay > > importHistory(
	DBContext& db,
	std::int32_t utc_offset_minutes,
	std::optional< std::string > from,
	std::optional< std::string > to );

[[nodiscard]] runtime::Task< std::int64_t > backdateImportTimes(
	DBContext& db,
	std::vector< std::vector< std::byte > > hashes,
	std::vector< std::int64_t > import_times );

} // namespace idhan::db
