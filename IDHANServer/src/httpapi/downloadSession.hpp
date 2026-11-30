#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "IDHANTypes.hpp"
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
	std::optional< std::string > name;
	std::vector< std::string > urls {};
};

struct DownloadSessionUrlsRequest
{
	std::vector< std::string > urls;
};

struct DownloadSessionSummary
{
	DownloadSessionID id;
	std::string name;
	bool is_subscription;
};

struct DownloadSessionResponse
{
	DownloadSessionID id;
	std::string name;
	bool queued;
	bool is_subscription;
};

struct DownloadSessionStatusResponse
{
	DownloadSessionID id;
	std::string name;
	bool is_subscription;
	std::size_t pending;
	std::size_t running;
	bool failed;
	http::JsonDocument results;
	http::JsonDocument urls;
};

struct DownloadSessionUrlsResponse
{
	std::size_t queued;
};

void setDownloadSessionService( downloader::DownloadService* service ) noexcept;

[[= http::Endpoint { proxygen::HTTPMethod::POST, "/download/session" }]][ [= http::Group { "Downloader" }] ][
	[= http::Output< http::ErrorResponse > { 409 }] ] http::HTTPTask< http::JsonResult< DownloadSessionResponse > >
	createDownloadSession( http::JsonBody< DownloadSessionRequest > body );

[[= http::Endpoint { proxygen::HTTPMethod::GET, "/download/session" }]]
	[ [= http::Group { "Downloader" }] ] http::HTTPTask< http::JsonResult< std::vector< DownloadSessionSummary > > >
		listDownloadSessions();

[[= http::Endpoint { proxygen::HTTPMethod::GET, "/download/session/{session_id}" }]][
	[= http::Group { "Downloader" }] ][ [= http::Validation< http::validation::PositiveInteger< DownloadSessionID > > {
	"session_id" }] ] http::HTTPTask< http::JsonResult< DownloadSessionStatusResponse > >
	downloadSessionStatus( http::RequestContext context );

[[= http::Endpoint { proxygen::HTTPMethod::POST,
                     "/download/session/{session_id}/urls" }]][ [= http::Group { "Downloader" }] ][
	[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > > { "session_id" }] ][
	[= http::Output< http::ErrorResponse > { 403 }] ] http::HTTPTask< http::JsonResult< DownloadSessionUrlsResponse > >
	addDownloadSessionUrls( http::RequestContext context, http::JsonBody< DownloadSessionUrlsRequest > body );

[[= http::Endpoint { proxygen::HTTPMethod::DELETE, "/download/session/{session_id}" }]][
	[= http::Group { "Downloader" }] ][ [= http::Validation< http::validation::PositiveInteger< DownloadSessionID > > {
	"session_id" }] ][ [= http::Output< http::ErrorResponse > {
	403 }] ] http::HTTPTask< std::variant< http::EmptyResponse<>, http::Response > >
	deleteDownloadSession( http::RequestContext context );

} // namespace idhan::httpapi
