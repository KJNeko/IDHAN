#pragma once

#include <map>
#include <optional>
#include <string>

#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/routing/RouteSpec.hpp"

namespace idhan::db
{
class DBContext;
}

namespace idhan::downloader
{
class ServerDownloadSessions;
}

namespace idhan::httpapi
{

using DownloaderUserAgentUpdates = std::map< std::string, std::optional< std::string > >;

struct DownloaderUserAgentOverrides
{
	std::map< std::string, std::string > hosts;
};

struct DownloaderUserAgentsUpdated
{
	bool updated;
};

void setDownloaderUserAgentService( downloader::ServerDownloadSessions* service ) noexcept;

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/downloader/user-agents"}]]
[[= http::Group{"Downloader"}]]
http::HTTPTask< http::JsonResult< DownloaderUserAgentOverrides > >
listDownloaderUserAgents( db::DBContext& db );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/downloader/user-agents"}]]
[[= http::Group{"Downloader"}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Input< DownloaderUserAgentUpdates >{}]]
http::HTTPTask< http::JsonResult< DownloaderUserAgentsUpdated > >
setDownloaderUserAgents( db::DBContext& db, http::RequestContext context );
// clang-format on

} // namespace idhan::httpapi
