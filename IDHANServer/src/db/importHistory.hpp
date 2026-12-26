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
	std::int64_t deleted_size;
};

[[nodiscard]] runtime::Task< std::vector< ImportHistoryDay > > importHistory(
	DBContext& db,
	std::int32_t utc_offset_minutes,
	std::optional< std::string > from,
	std::optional< std::string > to );

[[nodiscard]] runtime::Task< std::int64_t > backdateImportTimes(
	DBContext& db,
	std::vector< std::vector< std::byte > > hashes,
	std::vector< std::int64_t > import_times,
	std::vector< std::int64_t > sizes );

struct DeletedFileHistory
{
	std::vector< std::byte > hash;
	std::optional< std::int64_t > import_time;
	std::int64_t delete_time;
	std::int64_t size;
};

[[nodiscard]] runtime::Task< std::int64_t > importDeletedFiles(
	DBContext& db,
	const std::vector< DeletedFileHistory >& files );

} // namespace idhan::db
