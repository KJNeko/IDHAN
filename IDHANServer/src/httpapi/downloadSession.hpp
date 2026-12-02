#pragma once

#include <optional>
#include <string>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/routing/RouteSpec.hpp"

namespace idhan::downloader
{
class ServerDownloadSessions;
}

namespace idhan::httpapi
{

struct DownloadSessionRequest
{
	std::optional< std::string > name;
	std::vector< std::string > urls {};
};

struct DownloadSessionResponse
{
	DownloadSessionID id;
	std::string name;
	bool queued;
	bool is_subscription;
};

void setDownloadSessionService( downloader::ServerDownloadSessions* service ) noexcept;

[[= http::Endpoint { proxygen::HTTPMethod::POST, "/download/session" }]][ [= http::Group { "Downloader" }] ][
	[= http::Output< http::ErrorResponse > { 400 }] ][ [= http::Output< http::ErrorResponse > { 409 }] ][
	[= http::Output< http::ErrorResponse > { 503 }] ] http::HTTPTask< http::JsonResult< DownloadSessionResponse > >
	createDownloadSession( http::JsonBody< DownloadSessionRequest > body );

} // namespace idhan::httpapi
