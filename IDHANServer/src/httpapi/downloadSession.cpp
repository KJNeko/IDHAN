#include "downloadSession.hpp"

#include <atomic>
#include <stdexcept>
#include <utility>

#include "idhan/downloader/DownloadService.hpp"

namespace idhan::httpapi
{

static std::atomic< downloader::DownloadService* > download_service {};

void setDownloadSessionService( downloader::DownloadService* service ) noexcept
{
	download_service.store( service );
}

http::HTTPTask< http::JsonResult< DownloadSessionResponse > > createDownloadSession(
	http::JsonBody< DownloadSessionRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	try
	{
		service->submit( std::move( body.value.urls ) );
	}
	catch ( const std::invalid_argument& error )
	{
		co_return http::Response::error( 400, error.what() );
	}

	co_return http::JsonResponse< DownloadSessionResponse > { DownloadSessionResponse { true } };
}

} // namespace idhan::httpapi
