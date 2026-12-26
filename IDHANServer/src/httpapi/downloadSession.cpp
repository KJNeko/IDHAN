#include "downloadSession.hpp"

#include <algorithm>
#include <atomic>
#include <format>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "apiAuth.hpp"
#include "db/subscriptionRecommendations.hpp"
#include "db/subscriptions.hpp"
#include "downloader/ServerDownloadSessions.hpp"
#include "idhan/db/DBError.hpp"
#include "idhan/http/response/ReflectedResponses.hpp"
#include "idhan/SHA256.hpp"

namespace idhan::httpapi
{

static std::atomic< downloader::ServerDownloadSessions* > download_service {};

bool downloadServiceAvailable() noexcept
{
	return download_service.load() != nullptr;
}

void setDownloadSessionService( downloader::ServerDownloadSessions* service ) noexcept
{
	download_service = service;
}

static runtime::Task< std::vector< SubscriptionGroupResponse > > subscriptionGroups(
	db::DBContext& db,
	const bool include_records,
	const std::vector< DownloadSessionID >& active,
	std::optional< std::vector< SubscriptionID > > affected = std::nullopt )
{
	auto groups { co_await db::subscriptionStatus( db, include_records, std::move( affected ) ) };

	std::vector< SubscriptionGroupResponse > result;
	result.reserve( groups.size() );
	for ( auto& group : groups )
	{
		std::vector< SubscriptionStatusResponse > items;
		items.reserve( group.items.size() );
		for ( auto& item : group.items )
		{
			const bool active_now { item.session_id && std::ranges::binary_search( active, *item.session_id ) };
			items.push_back(
				{ .id = item.id,
				  .parameters = { std::move( item.parameters ) },
				  .enabled = item.enabled,
				  .dead = item.dead,
				  .run_requested = item.run_requested,
				  .initial_sync_complete = item.initial_sync_complete,
				  .next_run_at = item.next_run_at,
				  .session_id = item.session_id,
				  .active = active_now,
				  .pending = item.ready && !active_now,
				  .last_finished_at = item.last_finished_at,
				  .last_error = std::move( item.last_error ),
				  .seconds_per_post = item.seconds_per_post,
				  .rate_post_count = item.rate_post_count,
				  .rate_window_seconds = item.rate_window_seconds,
				  .last_imported_count = item.last_imported_count,
				  .latest_post_at = item.latest_post_at,
				  .record_count = item.record_count,
				  .record_size_bytes = item.record_size_bytes,
				  .record_ids = std::move( item.record_ids ) } );
		}

		result.push_back(
			{ .id = group.id,
			  .name = std::move( group.name ),
			  .generator = std::move( group.generator ),
			  .site_id = group.origin.empty() ? std::nullopt : std::optional { std::move( group.origin ) },
			  .interval_seconds = group.interval_seconds,
			  .min_interval_seconds = group.min_interval_seconds,
			  .max_interval_seconds = group.max_interval_seconds,
			  .target_files_per_check = group.target_files_per_check,
			  .max_running = group.max_running,
			  .idle_seconds = group.idle_seconds,
			  .death_post_count = group.death_post_count,
			  .death_period_seconds = group.death_period_seconds,
			  .idle_until = group.idle_until,
			  .enabled = group.enabled,
			  .items = std::move( items ) } );
	}

	co_return result;
}

http::HTTPTask< http::JsonResult< std::vector< SubscriptionGroupResponse > > > listSubscriptions(
	db::DBContext& db,
	const http::Query< ListSubscriptionsQuery > query )
{
	std::vector< DownloadSessionID > active;
	if ( auto* service = download_service.load() ) active = co_await service->activeSessions();

	auto groups { co_await subscriptionGroups( db, query.value.include_records, active ) };
	if ( const auto limit { query.value.record_limit } )
	{
		for ( auto& group : groups )
			for ( auto& item : group.items )
			{
				auto& ids { item.record_ids };
				if ( std::ssize( ids ) > *limit ) ids.erase( ids.begin(), ids.end() - *limit );
			}
	}

	co_return http::JsonResponse< std::vector< SubscriptionGroupResponse > > { std::move( groups ) };
}

runtime::Task< std::vector< SubscriptionGroupResponse > > subscriptionSnapshot( db::DBContext& db )
{
	std::vector< DownloadSessionID > active;
	if ( auto* service = download_service.load() ) active = co_await service->activeSessions();

	co_return co_await subscriptionGroups( db, false, active );
}

http::HTTPTask< http::JsonResult< std::vector< RecordID > > > listSubscriptionRecords(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< ListSubscriptionRecordsQuery > query )
{
	const auto id { *context.parameters().scalar< SubscriptionID >( "subscription_id" ) };
	auto records { co_await db::subscriptionRecords( db, id, query.value.limit.value_or( 0 ) ) };
	if ( !records ) co_return http::Response::error( 404, "Subscription not found" );

	co_return http::JsonResponse< std::vector< RecordID > > { std::move( *records ) };
}

http::HTTPTask< http::JsonResult< std::vector< SubscriptionRecommendationResponse > > > listSubscriptionRecommendations(
	db::DBContext& db,
	http::Query< ListSubscriptionRecommendationsQuery > query )
{
	auto recommendations {
		co_await db::subscriptionRecommendations( db, query.value.include_disabled, query.value.limit )
	};

	std::vector< SubscriptionRecommendationResponse > result;
	result.reserve( recommendations.size() );
	for ( auto& recommendation : recommendations )
	{
		result.push_back(
			{ .id = recommendation.id,
			  .generator = std::move( recommendation.generator ),
			  .site_id = std::move( recommendation.origin ),
			  .parameters = { std::move( recommendation.parameters ) },
			  .label = std::move( recommendation.label ),
			  .disabled = recommendation.disabled,
			  .record_ids = std::move( recommendation.record_ids ) } );
	}

	co_return http::JsonResponse< std::vector< SubscriptionRecommendationResponse > > { std::move( result ) };
}

http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > > updateSubscriptionRecommendation(
	db::DBContext& db,
	http::RequestContext context,
	http::JsonBody< UpdateSubscriptionRecommendationRequest > body )
{
	const auto id { *context.parameters().scalar< SubscriptionRecommendationID >( "recommendation_id" ) };
	if ( !co_await db::setSubscriptionRecommendationDisabled( db, id, body.value.disabled ) )
		co_return http::Response::error( 404, "Subscription recommendation not found" );

	co_return http::EmptyResponse< 204 > {};
}

http::HTTPTask< http::JsonResult< std::vector< db::DownloadSessionError > > > listSubscriptionErrors(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto id { *context.parameters().scalar< SubscriptionID >( "subscription_id" ) };
	auto errors { co_await db::subscriptionErrors( db, id ) };
	if ( !errors ) co_return http::Response::error( 404, "Subscription not found" );

	co_return http::JsonResponse< std::vector< db::DownloadSessionError > > { std::move( *errors ) };
}

http::HTTPTask< std::variant< http::EmptyResponse< 202 >, http::Response > > runSubscription(
	http::RequestContext context,
	http::Query< RunSubscriptionQuery > query )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< SubscriptionID >( "subscription_id" ) };
	switch ( co_await service->requestSubscription( id, query.value.force_sync ) )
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

static http::Response removalError( const db::DownloadRemoval removal, const std::string_view subject )
{
	if ( removal == db::DownloadRemoval::missing )
		return http::Response::error( 404, std::format( "{} not found", subject ) );

	return http::Response::error( 409, std::format( "{} still has queued or running work", subject ) );
}

static bool isConstraint( const db::DBConstraintError& error, const std::string_view constraint )
{
	return error.diagnostics().constraint == constraint;
}

http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > > updateSubscription(
	http::RequestContext context,
	http::JsonBody< UpdateSubscriptionRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< SubscriptionID >( "subscription_id" ) };
	try
	{
		const auto result {
			co_await service->updateSubscription( id, std::move( body.value.parameters ), body.value.enabled )
		};
		if ( result == db::SubscriptionChange::missing )
			co_return http::Response::error( 404, "Subscription not found" );

		if ( result == db::SubscriptionChange::busy )
			co_return http::Response::error(
				409, "Subscription is running; wait for it to finish before changing its parameters" );

		co_return http::EmptyResponse< 204 > {};
	}
	catch ( const std::invalid_argument& error )
	{
		co_return http::Response::error( 400, error.what() );
	}
	catch ( const db::DBConstraintError& error )
	{
		if ( !isConstraint( error, "subscriptions_group_parameters_idx" ) ) throw;

		co_return http::Response::error( 409, "The group already has a subscription with these parameters" );
	}
}

http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > > deleteSubscription(
	http::RequestContext context )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< SubscriptionID >( "subscription_id" ) };
	const auto removal { co_await service->deleteSubscription( id ) };
	if ( removal != db::DownloadRemoval::removed ) co_return removalError( removal, "Subscription" );

	co_return http::EmptyResponse< 204 > {};
}

http::HTTPTask< http::JsonResult< CreatedSubscriptionGroupResponse, 201 > > createSubscriptionGroup(
	http::JsonBody< CreateSubscriptionGroupRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	auto& request { body.value };
	db::NewSubscriptionGroup group {
		.name = std::move( request.name ),
		.generator = generatorKey( request.parser, request.generator ),
		.origin = std::move( request.site_id ).value_or( "" ),
		.interval_seconds = request.interval_seconds,
		.min_interval_seconds = request.min_interval_seconds,
		.max_interval_seconds = request.max_interval_seconds,
		.target_files_per_check = request.target_files_per_check,
		.max_running = request.max_running,
		.idle_seconds = request.idle_seconds,
		.death_post_count = request.death_post_count,
		.death_period_seconds = request.death_period_seconds,
		.enabled = request.enabled
	};
	try
	{
		const auto id { co_await service->createSubscriptionGroup( std::move( group ) ) };
		co_return http::JsonResponse< CreatedSubscriptionGroupResponse, 201 > { { id } };
	}
	catch ( const std::invalid_argument& error )
	{
		co_return http::Response::error( 400, error.what() );
	}
	catch ( const db::DBConstraintError& error )
	{
		if ( isConstraint( error, "subscription_groups_interval_bounds_check" ) )
			co_return http::Response::error( 400, "min_interval_seconds must not exceed max_interval_seconds" );
		if ( !isConstraint( error, "subscription_groups_name_check" ) ) throw;

		co_return http::Response::error( 400, "A subscription group name must be 1 to 200 characters" );
	}
}

http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > > updateSubscriptionGroup(
	http::RequestContext context,
	http::JsonBody< UpdateSubscriptionGroupRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< SubscriptionGroupID >( "group_id" ) };
	auto& request { body.value };
	db::SubscriptionGroupChanges changes {
		.name = std::move( request.name ),
		.origin = std::move( request.site_id ),
		.interval_seconds = request.interval_seconds,
		.min_interval_seconds = request.min_interval_seconds,
		.max_interval_seconds = request.max_interval_seconds,
		.target_files_per_check = request.target_files_per_check,
		.max_running = request.max_running,
		.idle_seconds = request.idle_seconds,
		.death_post_count = request.death_post_count,
		.death_period_seconds = request.death_period_seconds,
		.enabled = request.enabled
	};
	try
	{
		if ( !co_await service->updateSubscriptionGroup( id, std::move( changes ) ) )
			co_return http::Response::error( 404, "Subscription group not found" );

		co_return http::EmptyResponse< 204 > {};
	}
	catch ( const std::invalid_argument& error )
	{
		co_return http::Response::error( 400, error.what() );
	}
	catch ( const db::DBConstraintError& error )
	{
		if ( isConstraint( error, "subscription_groups_interval_bounds_check" ) )
			co_return http::Response::error( 400, "min_interval_seconds must not exceed max_interval_seconds" );
		if ( !isConstraint( error, "subscription_groups_name_check" ) ) throw;

		co_return http::Response::error( 400, "A subscription group name must be 1 to 200 characters" );
	}
}

http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > > deleteSubscriptionGroup(
	http::RequestContext context )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< SubscriptionGroupID >( "group_id" ) };
	const auto removal { co_await service->deleteSubscriptionGroup( id ) };
	if ( removal != db::DownloadRemoval::removed ) co_return removalError( removal, "Subscription group" );

	co_return http::EmptyResponse< 204 > {};
}

http::HTTPTask< http::JsonResult< CreatedSubscriptionResponse, 201 > > addSubscription(
	http::RequestContext context,
	http::JsonBody< AddSubscriptionRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto group { *context.parameters().scalar< SubscriptionGroupID >( "group_id" ) };
	try
	{
		const auto id {
			co_await service->addSubscription( group, std::move( body.value.parameters ), body.value.enabled )
		};
		if ( !id ) co_return http::Response::error( 404, "Subscription group not found" );

		co_return http::JsonResponse< CreatedSubscriptionResponse, 201 > { { *id } };
	}
	catch ( const std::invalid_argument& error )
	{
		co_return http::Response::error( 400, error.what() );
	}
	catch ( const db::DBConstraintError& error )
	{
		if ( !isConstraint( error, "subscriptions_group_parameters_idx" ) ) throw;

		co_return http::Response::error( 409, "The group already has a subscription with these parameters" );
	}
}

http::HTTPTask< std::optional< http::Response > > submitDownloadUrl( std::string url )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	try
	{
		if ( !co_await service->submitUrl( std::move( url ) ) )
			co_return http::Response::error( 503, "Downloader is shutting down" );
	}
	catch ( const std::invalid_argument& error )
	{
		co_return http::Response::error( 400, error.what() );
	}

	co_return std::nullopt;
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
		if ( !isConstraint( error, "download_sessions_name_lower_idx" ) ) throw;

		co_return http::Response::error( 409, "A download session with that name already exists" );
	}
}

http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > > renameDownloaderSession(
	db::DBContext& db,
	http::RequestContext context,
	http::JsonBody< RenameDownloaderSessionRequest > body )
{
	const auto id { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	auto& name { body.value.name };
	if ( downloader::isBlank( name ) ) co_return http::Response::error( 400, "A download session needs a name" );

	try
	{
		if ( !co_await db::renameDownloadSession( db, id, std::move( name ) ) )
			co_return http::Response::error( 404, "Download session not found" );

		if ( auto* service = download_service.load() ) co_await service->notifySessionChanged( id );
		co_return http::EmptyResponse< 204 > {};
	}
	catch ( const db::DBConstraintError& error )
	{
		if ( !isConstraint( error, "download_sessions_name_lower_idx" ) ) throw;

		co_return http::Response::error( 409, "A download session with that name already exists" );
	}
}

http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > > deleteDownloaderSession(
	http::RequestContext context )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto id { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	const auto removal { co_await service->deleteSession( id ) };
	if ( removal != db::DownloadRemoval::removed ) co_return removalError( removal, "Download session" );

	co_return http::EmptyResponse< 204 > {};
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
	const auto result { co_await service->retryWork( session, id ) };
	using downloader::RetryDownloadWorkResult;
	if ( result == RetryDownloadWorkResult::accepted ) co_return http::EmptyResponse< 202 > {};

	if ( result == RetryDownloadWorkResult::missing_item )
		co_return http::Response::error( 404, std::format( "URL ID {} does not exist in session {}", id, session ) );

	if ( result == RetryDownloadWorkResult::not_retryable )
		co_return http::Response::error( 409, std::format( "URL ID {} in session {} cannot be retried", id, session ) );

	co_return http::Response::error( 503, "Downloader is shutting down" );
}

http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > > silenceDownloadError(
	db::DBContext& db,
	http::RequestContext context,
	http::JsonBody< SilenceDownloadErrorRequest > body )
{
	const auto session { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	const auto item { *context.parameters().scalar< SessionUrlID >( "url_id" ) };
	if ( !co_await db::setDownloadErrorSilenced( db, session, item, body.value.silenced ) )
		co_return http::Response::error( 404, "Failed download item not found" );

	if ( auto* service = download_service.load() ) co_await service->notifySessionChanged( session, item );
	co_return http::EmptyResponse< 204 > {};
}

http::HTTPTask< http::JsonResult< RetryFailedSessionResponse, 202 > > retryFailedDownloaderSession(
	http::RequestContext context )
{
	auto* service { download_service.load() };
	if ( !service ) co_return http::Response::error( 503, "Downloader is unavailable" );

	const auto session { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	const auto result { co_await service->retryFailed( session ) };
	if ( result ) co_return http::JsonResponse< RetryFailedSessionResponse, 202 > { { *result } };

	if ( result.error() == downloader::AddDownloadWorkError::missing_session )
		co_return http::Response::error( 404, "Download session not found" );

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
		.canceled = session.canceled,
		.skipped = session.skipped,
		.unavailable = session.unavailable,
		.unresolved = session.unresolved
	};
}

struct DownloadListsUpdate
{
	std::string type { "download-list.changed" };
	bool replace_sessions;
	std::vector< DownloaderSessionStatusResponse > sessions {};
	std::vector< DownloadSessionID > removed_sessions {};
	bool replace_groups;
	std::vector< SubscriptionGroupResponse > groups {};
};

runtime::Task< http::SSEInitialEvent > downloadListsEvent(
	db::DBContext& db,
	const bool replace_sessions,
	std::vector< DownloadSessionID > sessions,
	const bool replace_groups,
	std::vector< SubscriptionID > subscriptions )
{
	DownloadListsUpdate update { .replace_sessions = replace_sessions, .replace_groups = replace_groups };
	std::vector< DownloadSessionID > active;
	if ( auto* service = download_service.load() ) active = co_await service->activeSessions();

	if ( replace_sessions || !sessions.empty() )
	{
		auto rows { replace_sessions ? co_await db::downloadSessionStatus( db, true ) :
		                               co_await db::downloadSessionStatuses( db, sessions ) };
		if ( !replace_sessions )
		{
			for ( const auto id : sessions )
				if ( !std::ranges::binary_search( rows, id, {}, &db::DownloadSessionStatus::id ) )
					update.removed_sessions.push_back( id );
		}

		update.sessions.reserve( rows.size() );
		for ( auto& row : rows )
		{
			const bool running { std::ranges::binary_search( active, row.id ) };
			update.sessions.push_back( sessionStatus( std::move( row ), running ) );
		}
	}

	if ( replace_groups )
		update.groups = co_await subscriptionGroups( db, false, active );
	else if ( !subscriptions.empty() )
		update.groups = co_await subscriptionGroups( db, false, active, std::move( subscriptions ) );

	auto json { http::serializeJson( update ) };
	if ( !json ) throw std::runtime_error { "Could not serialize download list event" };
	auto payload { http::ValidatedJson::parse( std::move( *json ) ) };
	if ( !payload ) throw std::runtime_error { "Invalid download list event" };

	co_return http::SSEInitialEvent { std::move( update.type ), {}, std::move( *payload ) };
}

runtime::Task< std::vector< DownloaderSessionStatusResponse > > sessionSnapshot(
	db::DBContext& db,
	std::optional< std::vector< DownloadSessionID > > ids )
{
	std::vector< DownloadSessionID > active;
	if ( auto* service = download_service.load() ) active = co_await service->activeSessions();

	auto rows { ids ? co_await db::downloadSessionStatuses( db, std::move( *ids ) ) :
	                  co_await db::downloadSessionStatus( db, true ) };

	std::vector< DownloaderSessionStatusResponse > sessions;
	sessions.reserve( rows.size() );
	for ( auto& row : rows )
	{
		const bool running { std::ranges::binary_search( active, row.id ) };
		sessions.push_back( sessionStatus( std::move( row ), running ) );
	}

	co_return sessions;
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

static DownloaderSessionWorkResponse sessionWork( db::DownloadSessionWorkStatus work )
{
	return {
		.id = work.id,
		.parent_id = work.parent_id,
		.status = std::move( work.status ),
		.created_at = work.created_at,
		.finished_at = work.finished_at,
		.error_message = std::move( work.error_message ),
		.unavailable_reason = std::move( work.unavailable_reason ),
		.error_silenced = work.error_silenced,
		.url = std::move( work.url ),
		.tags = jsonDocument( std::move( work.tags_json ) ),
		.generator_invocation = jsonDocument( std::move( work.generator_json ) ),
		.record_ids = std::move( work.record_ids )
	};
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
		for ( auto& work : *details->work ) items.push_back( sessionWork( std::move( work ) ) );
	}

	co_return http::JsonResponse< DownloaderSessionDetailsResponse > { std::move( result ) };
}

http::HTTPTask< http::JsonResult< std::vector< db::DownloadSessionUrl > > > listDownloaderSessionUrls(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto session_id { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	auto urls { co_await db::downloadSessionUrls( db, session_id ) };
	if ( !urls ) co_return http::Response::error( 404, "Download session not found" );

	co_return http::JsonResponse< std::vector< db::DownloadSessionUrl > > { std::move( *urls ) };
}

http::HTTPTask< http::JsonResult< std::vector< db::DownloadSessionError > > > listDownloaderSessionErrors(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto session_id { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	auto errors { co_await db::downloadSessionErrors( db, session_id ) };
	if ( !errors ) co_return http::Response::error( 404, "Download session not found" );

	co_return http::JsonResponse< std::vector< db::DownloadSessionError > > { std::move( *errors ) };
}

http::HTTPTask< http::JsonResult< std::vector< DownloaderSessionWorkResponse > > > lookupDownloaderSessionItems(
	db::DBContext& db,
	http::RequestContext context,
	http::JsonBody< LookupDownloadItemsRequest > body )
{
	const auto id { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	auto rows { co_await db::downloadSessionItems( db, id, std::move( body.value.ids ) ) };
	std::vector< DownloaderSessionWorkResponse > result;
	result.reserve( rows.size() );
	for ( auto& row : rows ) result.push_back( sessionWork( std::move( row ) ) );
	co_return http::JsonResponse< std::vector< DownloaderSessionWorkResponse > > { std::move( result ) };
}

http::HTTPTask< http::JsonResult< DownloaderSessionWorkResponse > > getDownloaderSessionItem(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto session_id { *context.parameters().scalar< DownloadSessionID >( "id" ) };
	const auto item_id { *context.parameters().scalar< SessionUrlID >( "url_id" ) };
	auto work { co_await db::downloadSessionItem( db, session_id, item_id ) };
	if ( !work )
		co_return http::Response::error(
			404, std::format( "URL ID {} does not exist in session {}", item_id, session_id ) );

	co_return http::JsonResponse< DownloaderSessionWorkResponse > { sessionWork( std::move( *work ) ) };
}

static DownloaderGeneratorParameter parameterSchema( const StringParameter& parameter )
{
	DownloaderGeneratorParameter schema { parameter.m_key, parameter.m_name, "string", parameter.optional };
	if ( parameter.m_default ) schema.default_value = *parameter.m_default;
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

		auto key { generatorKey( parser, generator ) };
		result.push_back(
			{ std::move( key ),
			  std::move( parser ),
			  std::move( generator ),
			  std::move( schema ),
			  std::move( sites ) } );
	}

	co_return http::JsonResponse< std::vector< DownloaderGeneratorResponse > > { std::move( result ) };
}

static std::string oauthOwner( const http::RequestContext& context )
{
	const auto key { SHA256::fromHex( apiRequestKey( context.message(), context.parameters() ) ) };
	return key ? SHA256::hash( key->data() ).hex() : std::string {};
}

static http::Response oauthError( const downloader::OAuthLoginError error )
{
	using enum downloader::OAuthLoginError;
	switch ( error )
	{
		case unavailable:
			return http::Response::error( 503, "Downloader is unavailable" );
		case unknown_provider:
			return http::Response::error( 404, "OAuth sign-in is unavailable for this parser" );
		case missing_client:
			return http::Response::error( 400, "Save the OAuth client ID and any required client secret first" );
		case invalid_callback:
			return http::Response::error( 400, "The callback URL does not match this sign-in" );
		case expired:
			return http::Response::error( 410, "This OAuth attempt has expired or was already used. Start again." );
		case busy:
			return http::Response::error( 409, "OAuth work is in progress or the client credentials changed" );
		case rejected:
			return http::Response::error(
				400, "The provider rejected the authorization code or OAuth client. Start again." );
		case upstream:
			return http::Response::error( 502, "The provider could not issue OAuth tokens. Start again." );
	}
	std::unreachable();
}

http::HTTPTask< http::JsonResult< std::vector< OAuthProviderResponse > > > listOAuthProviders()
{
	std::vector< OAuthProviderResponse > providers;
	if ( auto* service { download_service.load() } )
	{
		auto listed { co_await service->oauthProviders() };
		for ( auto& provider : listed )
			providers.push_back(
				{ std::move( provider.parser ),
				  std::move( provider.hostname ),
				  std::move( provider.setup_instructions ) } );
	}
	co_return http::JsonResponse< std::vector< OAuthProviderResponse > > { std::move( providers ) };
}

http::HTTPTask< http::JsonResult< OAuthAttemptResponse > > startDownloaderOAuth(
	http::RequestContext context,
	http::JsonBody< StartOAuthRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return oauthError( downloader::OAuthLoginError::unavailable );
	auto result { co_await service->beginOAuth( std::move( body.value.parser ), oauthOwner( context ) ) };
	if ( !result ) co_return oauthError( result.error() );

	http::JsonResponse< OAuthAttemptResponse > response {
		{ std::move( result->id ), std::move( result->authorization_url ), std::move( result->callback_url ) }
	};
	response.headers.set( "Cache-Control", "no-store" );
	co_return response;
}

http::HTTPTask< http::JsonResult< OAuthCompleteResponse > > completeDownloaderOAuth(
	http::RequestContext context,
	http::JsonBody< CompleteOAuthRequest > body )
{
	auto* service { download_service.load() };
	if ( !service ) co_return oauthError( downloader::OAuthLoginError::unavailable );
	if ( body.value.id.size() != 43 || body.value.callback_url.size() > 8192 )
		co_return oauthError( downloader::OAuthLoginError::invalid_callback );
	auto result { co_await service->completeOAuth(
		std::move( body.value.id ), std::move( body.value.callback_url ), oauthOwner( context ) ) };
	if ( !result ) co_return oauthError( result.error() );

	http::JsonResponse< OAuthCompleteResponse > response { { std::move( *result ) } };
	response.headers.set( "Cache-Control", "no-store" );
	co_return response;
}

} // namespace idhan::httpapi
