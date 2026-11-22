#pragma once

#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/routing/RouteSpec.hpp"

namespace idhan::httpapi
{

struct EventsQuery
{
	http::possiblyMissing< std::string > filter;
};

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/events"}]]
[[= http::Group{"Events"}]]
http::HTTPTask< http::EncodedResult< std::string, "text/event-stream" > > events( http::Query< EventsQuery > query );
// clang-format on

} // namespace idhan::httpapi
