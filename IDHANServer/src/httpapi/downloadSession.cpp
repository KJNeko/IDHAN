#include "downloadSession.hpp"

#include <atomic>
#include <stdexcept>
#include <utility>

#include "downloader/ServerDownloadSessions.hpp"
#include "idhan/db/DBError.hpp"

namespace idhan::httpapi
{

static std::atomic< downloader::ServerDownloadSessions* > download_service {};

void setDownloadSessionService( downloader::ServerDownloadSessions* service ) noexcept
{
	download_service = service;
}

http::HTTPTask< http::JsonResult< DownloadSessionResponse > > createDownloadSession(
	http::JsonBody< DownloadSessionRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const bool queued { !body.value.urls.empty() };
	if ( !body.value.name && !queued ) co_return http::Response::error( 400, "A download session needs a name" );

	try
	{
		auto session { co_await service->create( std::move( body.value.name ), std::move( body.value.urls ) ) };
		if ( !session ) co_return http::Response::error( 503, "Downloader is shutting down" );

		co_return http::JsonResponse< DownloadSessionResponse > {
			{ session->id, std::move( session->name ), queued, false }
		};
	}
	catch ( const std::invalid_argument& error )
	{
		co_return http::Response::error( 400, error.what() );
	}
	catch ( const db::DBConstraintError& error )
	{
		if ( error.diagnostics().constraint != "download_sessions_name_lower_idx" ) throw;

		co_return http::Response::error( 409, "A download session with that name already exists" );
	}
}

}
