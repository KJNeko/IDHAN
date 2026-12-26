#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/http/response/ErrorResponse.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/routing/RouteSpec.hpp"
#include "idhan/http/json/possiblyMissing.hpp"

namespace idhan::db
{
class DBContext;
}

namespace idhan::httpapi
{

struct CacheStatsQuery
{
	http::possiblyMissing< bool > include_thumbnail_size;
};

struct LookupCacheStats
{
	std::string display_name;
	bool enabled;
	std::size_t entries;
	std::size_t used_bytes;
	std::size_t capacity_bytes;
	std::optional< std::size_t > allocated_bytes;
	std::uint64_t hits;
	std::uint64_t misses;
	std::optional< double > hit_rate;
	std::uint64_t insertions;
	std::uint64_t evictions;
};

struct ThumbnailCacheStats
{
	bool writes_enabled;
	std::vector< std::size_t > cacheable_sizes;
	std::optional< std::size_t > entries;
	std::optional< std::uint64_t > used_bytes;
	std::uint64_t hits;
	std::uint64_t misses;
	std::optional< double > hit_rate;
	std::uint64_t writes;
};

struct CacheStatsResponse
{
	std::map< std::string, LookupCacheStats > caches;
	ThumbnailCacheStats thumbnails;
};

// clang-format off
[[= http::Get{"/stats/cache"}]]
[[= http::Summary{"Read server cache statistics"}]]
[[= http::Description{"Counters cover this server process. Hit rates are fractions from 0 to 1, or null before the first lookup. ID sets report live ID bytes and allocated storage. Other lookup caches estimate used bytes and return null for allocated_bytes. Set include_thumbnail_size=true to scan disk for thumbnail entries and bytes."}]]
[[= http::Group{"Maintenance"}]]
[[= http::Output< http::ErrorResponse >{500}]]
http::HTTPTask< http::JsonResult< CacheStatsResponse > > cacheStats( http::Query< CacheStatsQuery > query );
// clang-format on

// clang-format off
[[= http::Get{"/stats/cache.html"}]]
[[= http::Summary{"View cache usage and hit rates"}]]
[[= http::Group{"Maintenance"}]]
[[= http::Output< http::ErrorResponse >{500}]]
http::HTTPTask< http::EncodedResult< std::string, "text/html" > > cacheStatsPage( http::Query< CacheStatsQuery > query );
// clang-format on

struct ParseMimeQuery
{
	http::possiblyMissing< std::string > filename;
};

struct[ [= http::SchemaName { "DatabaseSunburst" }] ] SunburstResponse
{
	struct SunburstIndex
	{
		std::string name;
		[[= http::Name { "value" }]][ [= http::Minimum { 0 }] ] std::int64_t size;
	};

	struct SunburstTable
	{
		std::string name;
		[[= http::Name { "value" }]][ [= http::Minimum { 0 }] ] std::int64_t size;
		[[= http::Name { "children" }]] std::vector< SunburstIndex > indexes;
	};

	std::string name;
	std::vector< SunburstTable > children;
};

struct[ [= http::SchemaName { "DatabaseStats" }] ] DatabaseStatsResponse
{
	[[= http::Minimum { 0 }]] std::int64_t records;
	[[= http::Minimum { 0 }]] std::int64_t tags;
	std::size_t clusters;
	[[= http::Minimum { 0 }]] std::int64_t mappings;
	bool mappings_estimated;
};

struct[ [= http::SchemaName { "PurgeThumbnails" }] ] PurgeThumbnailsResponse
{
	bool success { true };
	std::uint64_t deleted_count;
	std::string message { "Thumbnails purged successfully" };
};

using MimeListResponse = std::map< std::string, std::string >;

struct[ [= http::SchemaName { "MimeMetadata" }] ] MimeMetadataResponse
{
	std::string name;
	http::possiblyMissing< std::size_t > count;
	http::possiblyMissing< std::size_t > uncompressed_size;
	http::JsonDocument extra;
};

struct[ [= http::SchemaName { "MimeMetadataError" }] ] MimeMetadataErrorResponse
{
	http::possiblyMissing< std::string > name;
	std::string error;
};

struct[ [= http::SchemaName { "ParsedMime" }] ] ParsedMimeResponse
{
	bool success { true };
	std::string mime;
	[[= http::Minimum { 1 }]] MimeID mime_id;
	std::uint16_t generic_mime_id;
	std::vector< std::variant< MimeMetadataResponse, MimeMetadataErrorResponse > > metadata_modules;
};

struct[ [= http::SchemaName { "UnrecognizedMime" }] ] UnrecognizedMimeResponse
{
	bool success { false };
	std::string error { "Failed to parse mime type" };
};

using ParseMimeResponse = std::variant< ParsedMimeResponse, UnrecognizedMimeResponse >;

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/db/stats/sunburst"}]]
[[= http::Group{"Maintenance"}]]
http::HTTPTask< http::JsonResult< SunburstResponse > > sunburst( db::DBContext& db, [[maybe_unused]] http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/db/stats"}]]
[[= http::Group{"Maintenance"}]]
http::HTTPTask< http::JsonResult< DatabaseStatsResponse > > databaseStats( db::DBContext& db, [[maybe_unused]] http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/purge/thumbnails"}]]
[[= http::Group{"Maintenance"}]]
[[= http::Output< http::ErrorResponse >{500}]]
http::HTTPTask< http::JsonResult< PurgeThumbnailsResponse > > purgeThumbnails( [[maybe_unused]] db::DBContext& db, [[maybe_unused]] http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/mime"}]]
[[= http::Group{"Maintenance"}]]
http::HTTPTask< http::JsonResult< MimeListResponse > > listMimes( db::DBContext& db, [[maybe_unused]] http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/mime/parse"}]]
[[= http::Group{"Maintenance"}]]
[[= http::Input< http::RequestBody >{"application/octet-stream"}]]
[[= http::Output< http::ErrorResponse >{400}]]
http::HTTPTask< http::JsonResult< ParseMimeResponse > > parseMime( [[maybe_unused]] db::DBContext& db, http::RequestContext context, http::Query< ParseMimeQuery > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/mime/generate_thumbnail"}]]
[[= http::Group{"Maintenance"}]]
[[= http::Input< http::RequestBody >{"application/octet-stream"}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{500}]]
http::HTTPTask< http::EncodedResult< http::RequestBody, "image/webp" > > createThumbnail( [[maybe_unused]] db::DBContext& db, http::RequestContext context );
// clang-format on

} // namespace idhan::httpapi
