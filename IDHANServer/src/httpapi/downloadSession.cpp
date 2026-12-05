#include "downloadSession.hpp"

#include <algorithm>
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

http::HTTPTask< http::JsonResult< std::vector< SubscriptionStatusResponse > > > listSubscriptions( db::DBContext& db )
{
	auto rows { co_await db::subscriptionStatus( db ) };

	std::vector< SubscriptionID > running;
	if ( auto* service = download_service.load() ) running = co_await service->runningSubscriptions();

	std::vector< SubscriptionStatusResponse > result;
	result.reserve( rows.size() );
	for ( auto& row : rows )
	{
		result.push_back(
			{ .id = row.id,
			  .group = std::move( row.group ),
			  .generator = std::move( row.generator ),
			  .parameters = { std::move( row.parameters ) },
			  .enabled = row.enabled,
			  .dead = row.dead,
			  .run_requested = row.run_requested,
			  .next_run_at = row.next_run_at,
			  .session_id = row.session_id,
			  .active = std::ranges::contains( running, row.id ),
			  .last_finished_at = row.last_finished_at,
			  .last_error = std::move( row.last_error ) } );
	}

	co_return http::JsonResponse< std::vector< SubscriptionStatusResponse > > { std::move( result ) };
}

http::HTTPTask< std::variant< http::EmptyResponse< 202 >, http::Response > > runSubscription(
	http::RequestContext context )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< SubscriptionID >( "subscription_id" ) };
	switch ( co_await service->requestSubscription( id ) )
	{
		case db::SubscriptionRunRequest::accepted:
			co_return http::EmptyResponse< 202 > {};
		case db::SubscriptionRunRequest::missing:
			co_return http::Response::error( 404, "Subscription not found" );
		case db::SubscriptionRunRequest::disabled:
			co_return http::Response::error( 409, "Subscription is disabled" );
		case db::SubscriptionRunRequest::unavailable:
			co_return http::Response::error( 503, "Downloader is shutting down" );
	}
	std::unreachable();
}

http::HTTPTask< http::JsonResult< CreatedDownloaderSessionResponse, 201 > > createDownloaderSession(
	http::JsonBody< CreateDownloaderSessionRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	try
	{
		const auto id { co_await service->create( std::move( body.value.name ) ) };
		if ( !id ) co_return http::Response::error( 503, "Downloader is shutting down" );

		co_return http::JsonResponse< CreatedDownloaderSessionResponse, 201 > { { *id } };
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

http::HTTPTask< std::variant< http::EmptyResponse< 202 >, http::Response > > addDownloaderSessionWork(
	http::RequestContext context,
	http::JsonBody< AddDownloaderSessionWorkRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	try
	{
		const auto added_e {
			co_await service->addWork( id, std::move( body.value.urls ), std::move( body.value.generators ) )
		};
		if ( !added_e.has_value() )
		{
			if ( added_e.error() == downloader::AddDownloadWorkError::missing_session )
				co_return http::Response::error( 404, "Download session not found" );

			co_return http::Response::error( 503, "Downloader is shutting down" );
		}

		co_return http::EmptyResponse< 202 > {};
	}
	catch ( const std::invalid_argument& error )
	{
		co_return http::Response::error( 400, error.what() );
	}
}

http::HTTPTask< std::variant< http::EmptyResponse< 202 >, http::Response > > retryDownloaderSessionUrl(
	http::RequestContext context )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto session { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	const auto id { *context.parameters().scalar< SessionUrlID >( "url_id" ) };
	const auto result { co_await service->retryUrl( session, id ) };
	using downloader::RetryDownloadUrlResult;
	if ( result == RetryDownloadUrlResult::accepted ) co_return http::EmptyResponse< 202 > {};

	if ( result == RetryDownloadUrlResult::missing_url )
		co_return http::Response::error( 404, "URL not found in this download session" );

	if ( result == RetryDownloadUrlResult::not_failed )
		co_return http::Response::error( 409, "Only failed URLs can be retried" );

	co_return http::Response::error( 503, "Downloader is shutting down" );
}

static DownloaderSessionStatusResponse sessionStatus( db::DownloadSessionStatus session, const bool active )
{
	return {
		.id = session.id,
		.name = std::move( session.name ),
		.is_subscription = session.is_subscription,
		.active = active,
		.pending = session.pending,
		.running = session.running,
		.completed = session.completed,
		.failed = session.failed,
		.canceled = session.canceled
	};
}

http::HTTPTask< http::JsonResult< std::vector< DownloaderSessionStatusResponse > > > listDownloaderSessions(
	db::DBContext& db,
	const http::Query< ListDownloaderSessionsQuery > query )
{
	const auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	auto sessions { co_await db::downloadSessionStatus( db, query.value.show_subs.value_or( false ) ) };
	const auto active { co_await service->activeSessions() };
	std::vector< DownloaderSessionStatusResponse > result;
	result.reserve( sessions.size() );
	for ( auto& session : sessions )
	{
		const bool running { std::ranges::binary_search( active, session.id ) };
		result.push_back( sessionStatus( std::move( session ), running ) );
	}

	co_return http::JsonResponse< std::vector< DownloaderSessionStatusResponse > > { std::move( result ) };
}

static std::optional< http::JsonDocument > jsonDocument( std::optional< std::string > json )
{
	if ( !json ) return std::nullopt;

	return http::JsonDocument { std::move( *json ) };
}

http::HTTPTask< http::JsonResult< DownloaderSessionDetailsResponse > > getDownloaderSession(
	db::DBContext& db,
	http::RequestContext context,
	const http::Query< GetDownloaderSessionQuery > query )
{
	const auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto session_id { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	auto details { co_await db::downloadSessionDetails( db, session_id, query.value.show_urls ) };
	if ( !details ) co_return http::Response::error( 404, "Download session not found" );

	const bool active { co_await service->isActive( session_id ) };
	DownloaderSessionDetailsResponse result { .session = sessionStatus( std::move( details->session ), active ) };
	if ( details->work )
	{
		auto& items { result.items.emplace() };
		items.reserve( details->work->size() );
		for (
			auto& [ id, parent_id, status, created_at, finished_at, error_message, url, tags_json, generator_json, record_ids ] :
			*details->work )
		{
			items.push_back(
				{ .id = id,
				  .parent_id = parent_id,
				  .status = std::move( status ),
				  .created_at = created_at,
				  .finished_at = finished_at,
				  .error_message = std::move( error_message ),
				  .url = std::move( url ),
				  .tags = jsonDocument( std::move( tags_json ) ),
				  .generator_invocation = jsonDocument( std::move( generator_json ) ),
				  .record_ids = std::move( record_ids ) } );
		}
	}

	co_return http::JsonResponse< DownloaderSessionDetailsResponse > { std::move( result ) };
}

static DownloaderGeneratorParameter parameterSchema( const StringParameter& parameter )
{
	DownloaderGeneratorParameter schema { parameter.m_key, parameter.m_name, "string", parameter.optional };
	if ( !parameter.m_default.empty() ) schema.default_value = parameter.m_default;
	if ( !parameter.m_pattern.empty() ) schema.pattern = parameter.m_pattern;

	return schema;
}

static DownloaderGeneratorParameter parameterSchema( const IntegralParameter& parameter )
{
	DownloaderGeneratorParameter schema {
		.key = parameter.m_key,
		.name = parameter.m_name,
		.type = "integer",
		.optional = parameter.optional,
		.minimum = { parameter.min },
		.maximum = { parameter.max }
	};
	if ( parameter.m_default ) schema.default_value = *parameter.m_default;

	return schema;
}

http::HTTPTask< http::JsonResult< std::vector< DownloaderGeneratorResponse > > > listDownloaderGenerators()
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	auto generators { co_await service->generators() };
	std::vector< DownloaderGeneratorResponse > result;
	result.reserve( generators.size() );
	for ( auto& [ parser, generator, parameters, sites ] : generators )
	{
		std::vector< DownloaderGeneratorParameter > schema;
		schema.reserve( parameters.size() );
		for ( const auto& parameter : parameters )
			schema.push_back( std::visit( []( const auto& value ) { return parameterSchema( value ); }, parameter ) );

		result.push_back( { std::move( parser ), std::move( generator ), std::move( schema ), std::move( sites ) } );
	}

	co_return http::JsonResponse< std::vector< DownloaderGeneratorResponse > > { std::move( result ) };
}

} // namespace idhan::httpapi
