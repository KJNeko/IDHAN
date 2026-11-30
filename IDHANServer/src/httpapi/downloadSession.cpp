#include "downloadSession.hpp"

#include <atomic>
#include <stdexcept>
#include <utility>

#include "downloader/DownloadService.hpp"
#include "idhan/db/DBError.hpp"

namespace idhan::httpapi
{

static std::atomic< downloader::DownloadService* > download_service {};

void setDownloadSessionService( downloader::DownloadService* service ) noexcept
{
	download_service.store( service );
}

static http::Response sessionMutationError( const downloader::DownloadSessionMutationError error )
{
	using downloader::DownloadSessionMutationError;
	switch ( error )
	{
		case DownloadSessionMutationError::not_found:
			return http::Response::error( 404, "Download session not found" );
		case DownloadSessionMutationError::server_managed:
			return http::Response::error( 403, "Subscription sessions are managed by the server" );
		case DownloadSessionMutationError::unavailable:
			return http::Response::error( 503, "Downloader is shutting down" );
	}
	std::unreachable();
}

http::HTTPTask< http::JsonResult< DownloadSessionResponse > > createDownloadSession(
	http::JsonBody< DownloadSessionRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	if ( !body.value.name && body.value.urls.empty() )
		co_return http::Response::error( 400, "A download session needs a name" );

	try
	{
		const bool queued { !body.value.urls.empty() };
		auto session { co_await service->create( std::move( body.value.name ), std::move( body.value.urls ) ) };
		co_return http::JsonResponse< DownloadSessionResponse > {
			{ session.id, std::move( session.name ), queued, session.is_subscription }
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

http::HTTPTask< http::JsonResult< std::vector< DownloadSessionSummary > > > listDownloadSessions()
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	auto sessions { co_await service->list() };
	std::vector< DownloadSessionSummary > response;
	response.reserve( sessions.size() );
	for ( auto& session : sessions )
		response.push_back( { session.id, std::move( session.name ), session.is_subscription } );

	co_return http::JsonResponse< std::vector< DownloadSessionSummary > > { std::move( response ) };
}

http::HTTPTask< http::JsonResult< DownloadSessionStatusResponse > > downloadSessionStatus(
	http::RequestContext context )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< DownloadSessionID >( "session_id" ) };
	auto session { co_await service->status( id ) };
	if ( !session ) co_return http::Response::error( 404, "Download session not found" );

	auto& [ info, progress ] { *session };
	Json::StreamWriterBuilder writer;
	writer[ "indentation" ] = "";
	co_return http::JsonResponse< DownloadSessionStatusResponse > {
		{ info.id,
		  std::move( info.name ),
		  info.is_subscription,
		  progress.pending,
		  progress.running,
		  progress.failed,
		  { Json::writeString( writer, progress.results ) },
		  { Json::writeString( writer, progress.urls ) } }
	};
}

http::HTTPTask< http::JsonResult< DownloadSessionUrlsResponse > > addDownloadSessionUrls(
	http::RequestContext context,
	http::JsonBody< DownloadSessionUrlsRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< DownloadSessionID >( "session_id" ) };
	try
	{
		const auto queued_e { co_await service->addUrls( id, std::move( body.value.urls ) ) };
		if ( !queued_e.has_value() ) co_return sessionMutationError( queued_e.error() );

		const auto& queued { queued_e.value() };
		co_return http::JsonResponse< DownloadSessionUrlsResponse > { { queued } };
	}
	catch ( const std::invalid_argument& error )
	{
		co_return http::Response::error( 400, error.what() );
	}
}

http::HTTPTask< std::variant< http::EmptyResponse<>, http::Response > > deleteDownloadSession(
	http::RequestContext context )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< DownloadSessionID >( "session_id" ) };
	const auto removed_e { co_await service->remove( id ) };
	if ( !removed_e.has_value() ) co_return sessionMutationError( removed_e.error() );

	co_return http::EmptyResponse<> {};
}

} // namespace idhan::httpapi
