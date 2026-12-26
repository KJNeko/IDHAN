#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "db/importHistory.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/routing/RouteSpec.hpp"

namespace idhan::db
{
class DBContext;
}

namespace idhan::httpapi
{

struct ImportHistoryQuery
{
	http::possiblyMissing< std::string > from;
	http::possiblyMissing< std::string > to;
	[[ = http::Minimum { -840 }, = http::Maximum { 840 } ]] http::possiblyMissing< std::int16_t > utc_offset_minutes;
};

struct ImportHistoryResponse
{
	std::vector< db::ImportHistoryDay > days;
};

struct RecordImportTimeInput
{
	std::string sha256;
	[[= http::Minimum { 0 }]] std::int64_t import_time;
	[[= http::Minimum { 0 }]] http::possiblyMissing< std::int64_t > size;
};

struct SetImportTimesBody
{
	std::vector< RecordImportTimeInput > records;
};

struct ImportTimesUpdatedResponse
{
	std::int64_t updated;
};

// clang-format off
[[= http::Get{"/records/stats/imports"}]]
[[= http::Group{"Records"}]]
[[= http::Output< http::ErrorResponse >{400}]]
http::HTTPTask< http::JsonResult< ImportHistoryResponse > > getImportHistory( db::DBContext& db, http::Query< ImportHistoryQuery > query );
// clang-format on

// clang-format off
[[= http::Post{"/records/import-times"}]]
[[= http::Group{"Records"}]]
[[= http::Output< http::ErrorResponse >{400}]]
http::HTTPTask< http::JsonResult< ImportTimesUpdatedResponse > > setImportTimes( db::DBContext& db, http::JsonBody< SetImportTimesBody > body );
// clang-format on

struct DeletedFileInput
{
	std::string sha256;
	[[= http::Minimum { 0 }]] http::possiblyMissing< std::int64_t > import_time;
	[[= http::Minimum { 0 }]] std::int64_t delete_time;
	[[= http::Minimum { 0 }]] std::int64_t size;
};

struct DeletedHistoryBody
{
	std::vector< DeletedFileInput > records;
};

// clang-format off
[[= http::Post{"/records/deleted-history"}]]
[[= http::Group{"Records"}]]
[[= http::Output< http::ErrorResponse >{400}]]
http::HTTPTask< http::JsonResult< ImportTimesUpdatedResponse > > importDeletedHistory(
	db::DBContext& db, http::JsonBody< DeletedHistoryBody > body );
// clang-format on

} // namespace idhan::httpapi
