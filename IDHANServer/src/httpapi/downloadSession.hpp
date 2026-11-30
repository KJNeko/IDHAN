#pragma once

#include <string>
#include <vector>

#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/routing/RouteSpec.hpp"

namespace idhan::downloader
{
class DownloadService;
}

namespace idhan::httpapi
{

struct DownloadSessionRequest
{
	std::vector< std::string > urls;
};

struct DownloadSessionResponse
{
	bool queued;
};

void setDownloadSessionService( downloader::DownloadService* service ) noexcept;

[[= http::Endpoint { proxygen::HTTPMethod::POST, "/download/session" }]]
	[ [= http::Group { "Downloader" }] ] http::HTTPTask< http::JsonResult< DownloadSessionResponse > >
		createDownloadSession( http::JsonBody< DownloadSessionRequest > body );

} // namespace idhan::httpapi
