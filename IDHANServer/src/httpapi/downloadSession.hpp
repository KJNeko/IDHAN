#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "IDHANTypes.hpp"
#include "db/downloadSessions.hpp"
#include "idhan/downloader/GeneratorInvocation.hpp"
#include "idhan/http/json/possiblyMissing.hpp"
#include "idhan/http/reflection/JsonDocument.hpp"
#include "idhan/http/request/PathValidation.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/routing/RouteSpec.hpp"

namespace idhan::downloader
{
class ServerDownloadSessions;
}

namespace idhan::httpapi
{

struct CreateDownloaderSessionRequest
{
	std::optional< std::string > name;
};

struct CreatedDownloaderSessionResponse
{
	DownloadSessionID id;
};

struct AddDownloaderSessionWorkRequest
{
	std::vector< std::string > urls {};
	std::vector< downloader::GeneratorRequest > generators {};
};

struct ListDownloaderSessionsQuery
{
	std::optional< bool > show_subs;
};

struct GetDownloaderSessionQuery
{
	bool show_urls { true };
};

struct DownloaderSessionStatusResponse
{
	DownloadSessionID id;
	std::string name;
	bool is_subscription;
	bool active;
	std::int64_t pending;
	std::int64_t running;
	std::int64_t completed;
	std::int64_t failed;
	std::int64_t canceled;
};

struct DownloaderSessionWorkResponse
{
	SessionUrlID id;
	std::optional< SessionUrlID > parent_id;
	std::string status;
	std::int64_t created_at;
	std::optional< std::int64_t > finished_at;
	std::optional< std::string > error_message;
	std::optional< std::string > url;
	std::optional< http::JsonDocument > tags;
	std::optional< http::JsonDocument > generator_invocation;
	std::vector< db::DownloadSessionRecord > record_ids;
};

struct DownloaderSessionDetailsResponse
{
	DownloaderSessionStatusResponse session;
	http::possiblyMissing< std::vector< DownloaderSessionWorkResponse > > items {};
};

struct DownloaderGeneratorParameter
{
	std::string key;
	std::string name;
	std::string type;
	bool optional;
	http::possiblyMissing< std::variant< std::string, std::int64_t > > default_value {};
	http::possiblyMissing< std::string > pattern {};
	http::possiblyMissing< std::int64_t > minimum {};
	http::possiblyMissing< std::int64_t > maximum {};
};

struct DownloaderGeneratorResponse
{
	std::string parser;
	std::string generator;
	std::vector< DownloaderGeneratorParameter > parameters;
	std::vector< std::string > sites;
};

void setDownloadSessionService( downloader::ServerDownloadSessions* service ) noexcept;

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/downloader/sessions/create"}]]
[[= http::Group{"Downloader"}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< http::JsonResult< CreatedDownloaderSessionResponse, 201 > >
createDownloaderSession( http::JsonBody< CreateDownloaderSessionRequest > body );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/downloader/session/{id}/add"}]]
[[= http::Group{"Downloader"}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< std::variant< http::EmptyResponse< 202 >, http::Response > >
addDownloaderSessionWork( http::RequestContext context, http::JsonBody< AddDownloaderSessionWorkRequest > body );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/downloader/session/{id}/urls/{url_id}/retry"}]]
[[= http::Group{"Downloader"}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Validation< http::validation::PositiveInteger< SessionUrlID > >{"url_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< std::variant< http::EmptyResponse< 202 >, http::Response > >
retryDownloaderSessionUrl( http::RequestContext context );

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/downloader/sessions"}]]
[[= http::Group{"Downloader"}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< http::JsonResult< std::vector< DownloaderSessionStatusResponse > > >
listDownloaderSessions( db::DBContext& db, http::Query< ListDownloaderSessionsQuery > query );

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/downloader/session/{id}"}]]
[[= http::Group{"Downloader"}]]
[[= http::Description{"Work item timestamps are Unix seconds."}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< http::JsonResult< DownloaderSessionDetailsResponse > > getDownloaderSession(
	db::DBContext& db, http::RequestContext context, http::Query< GetDownloaderSessionQuery > query );

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/downloader/generators"}]]
[[= http::Group{"Downloader"}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< http::JsonResult< std::vector< DownloaderGeneratorResponse > > > listDownloaderGenerators();
// clang-format on

} // namespace idhan::httpapi
