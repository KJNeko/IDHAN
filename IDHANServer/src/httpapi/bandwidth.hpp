#pragma once

#include "db/bandwidth.hpp"
#include "idhan/http/json/possiblyMissing.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/routing/RouteSpec.hpp"

namespace idhan::httpapi
{

struct BandwidthRequest
{
	//! Unix seconds, inclusive start and exclusive end. Missing bounds include all history.
	http::possiblyMissing< std::int64_t > start;
	http::possiblyMissing< std::int64_t > end;
	//! Rolling window of completed seconds on the server, instead of explicit bounds.
	[[= http::Minimum { 1 }]] http::possiblyMissing< std::int32_t > seconds;
};

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/bandwidth"}]]
[[= http::Group{"Network"}]]
[[= http::Output< http::ErrorResponse >{400}]]
http::HTTPTask< http::JsonResult< std::vector< db::HostBandwidth > > > listBandwidth(
	db::DBContext& db, http::Query< BandwidthRequest > query );
// clang-format on

} // namespace idhan::httpapi
