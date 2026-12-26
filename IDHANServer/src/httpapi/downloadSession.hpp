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
#include "idhan/http/streaming/SSEEventHub.hpp"

namespace idhan::downloader
{
class ServerDownloadSessions;
}

namespace idhan::httpapi
{

[[nodiscard]] http::HTTPTask< std::optional< http::Response > > submitDownloadUrl( std::string url );

struct CreateDownloaderSessionRequest
{
	std::optional< std::string > name;
};

struct CreatedDownloaderSessionResponse
{
	DownloadSessionID id;
};

struct RenameDownloaderSessionRequest
{
	std::string name;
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

struct RunSubscriptionQuery
{
	bool force_sync { false };
};

struct RetryFailedSessionResponse
{
	std::int64_t queued;
};

struct SilenceDownloadErrorRequest
{
	bool silenced;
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
	std::int64_t skipped;
	std::int64_t unavailable;
	std::int64_t unresolved;
};

struct DownloaderSessionWorkResponse
{
	SessionUrlID id;
	std::optional< SessionUrlID > parent_id;
	std::string status;
	std::int64_t created_at;
	std::optional< std::int64_t > finished_at;
	std::optional< std::string > error_message;
	std::optional< std::string > unavailable_reason;
	bool error_silenced;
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
	//! Matches the generator field of a subscription group.
	std::string key;
	std::string parser;
	std::string generator;
	std::vector< DownloaderGeneratorParameter > parameters;
	std::vector< std::string > sites;
};

struct SubscriptionStatusResponse
{
	SubscriptionID id;
	http::JsonDocument parameters;
	bool enabled;
	bool dead;
	bool run_requested;
	bool initial_sync_complete;
	std::int64_t next_run_at;
	std::optional< DownloadSessionID > session_id;
	bool active;
	bool pending;
	std::optional< std::int64_t > last_finished_at;
	std::optional< std::string > last_error;
	//! Estimated seconds between posts, if enough dated posts were observed.
	std::optional< double > seconds_per_post;
	std::optional< std::int64_t > rate_post_count;
	std::optional< std::int64_t > rate_window_seconds;
	//! Files newly imported in the last run, if a count was recorded.
	std::optional< std::int64_t > last_imported_count;
	//! The newest post seen, in unix seconds; a subscription dies when this is too long ago.
	std::optional< std::int64_t > latest_post_at;
	std::int64_t record_count;
	std::int64_t record_size_bytes;
	std::vector< RecordID > record_ids;
};

struct SubscriptionGroupResponse
{
	SubscriptionGroupID id;
	std::string name;
	std::string generator;
	std::optional< std::string > site_id;
	std::int64_t interval_seconds;
	std::int64_t min_interval_seconds;
	std::int64_t max_interval_seconds;
	std::int32_t target_files_per_check;
	std::int32_t max_running;
	std::int64_t idle_seconds;
	std::int32_t death_post_count;
	std::int64_t death_period_seconds;
	//! When the group's idle period after its last run ends, while it is still idling.
	std::optional< std::int64_t > idle_until;
	bool enabled;
	std::vector< SubscriptionStatusResponse > items;
};

struct CreateSubscriptionGroupRequest
{
	std::string name;
	std::string parser;
	std::string generator;
	std::optional< std::string > site_id;
	//! Time between checks for a subscription without a post rate, or after a failed run.
	[[= http::Minimum { 60 }]][ [= http::Maximum { 31536000 }] ] std::int64_t interval_seconds { 2592000 };
	//! Shortest time between scheduled checks.
	[[ = http::Minimum { 60 }, = http::Maximum { 31536000 } ]] std::int64_t min_interval_seconds { 3600 };
	//! Longest time between scheduled checks.
	[[ = http::Minimum { 60 }, = http::Maximum { 31536000 } ]] std::int64_t max_interval_seconds { 604800 };
	[[= http::Minimum { 1 }]] std::int32_t target_files_per_check { 3 };
	//! How many subscriptions in the group may run at once.
	[[= http::Minimum { 1 }]][ [= http::Maximum { 100 }] ] std::int32_t max_running { 2 };
	//! How long the group stays idle after a run finishes before it starts the next one. Above zero, its
	//! subscriptions run one at a time. A requested run skips the wait.
	[[= http::Minimum { 0 }]][ [= http::Maximum { 31536000 }] ] std::int64_t idle_seconds { 0 };
	[[= http::Minimum { 0 }]] std::int32_t death_post_count { 1 };
	[[= http::Minimum { 86400 }]][ [= http::Maximum { 315360000 }] ] std::int64_t death_period_seconds { 15552000 };
	bool enabled { true };
};

struct CreatedSubscriptionGroupResponse
{
	SubscriptionGroupID id;
};

struct UpdateSubscriptionGroupRequest
{
	std::optional< std::string > name;
	//! An empty string lets a generator with one site choose it automatically.
	std::optional< std::string > site_id;
	//! Time between checks for a subscription without a post rate, or after a failed run.
	[[= http::Minimum { 60 }]][ [= http::Maximum { 31536000 }] ] std::optional< std::int64_t > interval_seconds;
	//! Shortest time between scheduled checks.
	[[ = http::Minimum { 60 }, = http::Maximum { 31536000 } ]] std::optional< std::int64_t > min_interval_seconds;
	//! Longest time between scheduled checks.
	[[ = http::Minimum { 60 }, = http::Maximum { 31536000 } ]] std::optional< std::int64_t > max_interval_seconds;
	[[= http::Minimum { 1 }]] std::optional< std::int32_t > target_files_per_check;
	[[= http::Minimum { 1 }]][ [= http::Maximum { 100 }] ] std::optional< std::int32_t > max_running;
	[[= http::Minimum { 0 }]][ [= http::Maximum { 31536000 }] ] std::optional< std::int64_t > idle_seconds;
	[[= http::Minimum { 0 }]] std::optional< std::int32_t > death_post_count;
	[[= http::Minimum { 86400 }]][ [= http::Maximum { 315360000 }] ] std::optional< std::int64_t > death_period_seconds;
	std::optional< bool > enabled;
};

struct AddSubscriptionRequest
{
	downloader::GeneratorParameters parameters {};
	bool enabled { true };
};

struct CreatedSubscriptionResponse
{
	SubscriptionID id;
};

struct UpdateSubscriptionRequest
{
	std::optional< downloader::GeneratorParameters > parameters;
	std::optional< bool > enabled;
};

struct ListSubscriptionRecommendationsQuery
{
	bool include_disabled { false };
	[[= http::Minimum { 1 }]][ [= http::Maximum { 1000 }] ] std::int32_t limit { 100 };
};

struct SubscriptionRecommendationResponse
{
	SubscriptionRecommendationID id;
	//! Matches the generator field of a subscription group.
	std::string generator;
	std::string site_id;
	http::JsonDocument parameters;
	std::optional< std::string > label;
	bool disabled;
	//! The recommending records, newest first.
	std::vector< RecordID > record_ids;
};

struct UpdateSubscriptionRecommendationRequest
{
	bool disabled;
};

[[nodiscard]] bool downloadServiceAvailable() noexcept;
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
[[= http::Description{"Queues a finished parser item or a failed file import again using the existing work item and its saved inputs."}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Validation< http::validation::PositiveInteger< SessionUrlID > >{"url_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< std::variant< http::EmptyResponse< 202 >, http::Response > >
retryDownloaderSessionUrl( http::RequestContext context );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/downloader/session/{id}/urls/{url_id}/silence"}]]
[[= http::Group{"Downloader"}]]
[[= http::Description{"Silences or restores a failed item's warning for all users without changing the failure."}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Validation< http::validation::PositiveInteger< SessionUrlID > >{"url_id"}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > > silenceDownloadError(
	db::DBContext& db,
	http::RequestContext context,
	http::JsonBody< SilenceDownloadErrorRequest > body );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/downloader/session/{id}/retry-failed"}]]
[[= http::Group{"Downloader"}]]
[[= http::Description{"Queues all currently failed work items in a download session again."}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< http::JsonResult< RetryFailedSessionResponse, 202 > > retryFailedDownloaderSession(
	http::RequestContext context );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/downloader/session/{id}/rename"}]]
[[= http::Group{"Downloader"}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > >
renameDownloaderSession( db::DBContext& db, http::RequestContext context, http::JsonBody< RenameDownloaderSessionRequest > body );

[[= http::Endpoint{proxygen::HTTPMethod::DELETE, "/downloader/session/{id}/delete"}]]
[[= http::Group{"Downloader"}]]
[[= http::Description{"Deletes an idle download session and its work items. Imported records are kept. A subscription that used the session starts a new one on its next check."}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > >
deleteDownloaderSession( http::RequestContext context );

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

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/downloader/session/{id}/urls"}]]
[[= http::Group{"Downloader"}]]
[[= http::Description{"Lists URL work items and their IDs for a download session."}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< std::vector< db::DownloadSessionUrl > > >
listDownloaderSessionUrls( db::DBContext& db, http::RequestContext context );

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/downloader/session/{id}/errors"}]]
[[= http::Group{"Downloader"}]]
[[= http::Description{"Lists failed work items in a download session, including their IDs, URLs, and error messages."}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< std::vector< db::DownloadSessionError > > >
listDownloaderSessionErrors( db::DBContext& db, http::RequestContext context );

struct LookupDownloadItemsRequest
{
	[[= http::Minimum { 1 }]] std::vector< SessionUrlID > ids;
};

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/downloader/session/{id}/items/lookup"}]]
[[= http::Group{"Downloader"}]]
[[= http::Description{"Retrieves selected download work items in a batch."}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
http::HTTPTask< http::JsonResult< std::vector< DownloaderSessionWorkResponse > > > lookupDownloaderSessionItems(
	db::DBContext& db, http::RequestContext context, http::JsonBody< LookupDownloadItemsRequest > body );

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/downloader/session/{id}/urls/{url_id}"}]]
[[= http::Group{"Downloader"}]]
[[= http::Description{"Returns a session work item, including its status, completion time, error, and record IDs. Timestamps are Unix seconds."}]]
[[= http::Validation< http::validation::PositiveInteger< DownloadSessionID > >{"id"}]]
[[= http::Validation< http::validation::PositiveInteger< SessionUrlID > >{"url_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< DownloaderSessionWorkResponse > >
getDownloaderSessionItem( db::DBContext& db, http::RequestContext context );

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/downloader/generators"}]]
[[= http::Group{"Downloader"}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< http::JsonResult< std::vector< DownloaderGeneratorResponse > > > listDownloaderGenerators();

struct OAuthProviderResponse
{
	std::string parser;
	std::string hostname;
	std::optional< std::string > setup_instructions;
};

struct StartOAuthRequest { std::string parser; };
struct CompleteOAuthRequest { std::string id; std::string callback_url; };
struct OAuthAttemptResponse { std::string id; std::string authorization_url; std::string callback_url; };
struct OAuthCompleteResponse { std::string hostname; };

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/downloader/oauth/providers"}]]
[[= http::Group{"Downloader"}]]
http::HTTPTask< http::JsonResult< std::vector< OAuthProviderResponse > > > listOAuthProviders();

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/downloader/oauth/start"}]]
[[= http::Group{"Downloader"}]]
[[= http::Description{"Start a PKCE sign-in for an enabled OAuth parser."}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< http::JsonResult< OAuthAttemptResponse > > startDownloaderOAuth(
	http::RequestContext context, http::JsonBody< StartOAuthRequest > body );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/downloader/oauth/complete"}]]
[[= http::Group{"Downloader"}]]
[[= http::Description{"Exchange a provider callback URL for tokens and resume pending downloader work."}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{410}]]
[[= http::Output< http::ErrorResponse >{502}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< http::JsonResult< OAuthCompleteResponse > > completeDownloaderOAuth(
	http::RequestContext context, http::JsonBody< CompleteOAuthRequest > body );

struct ListSubscriptionsQuery
{
	bool include_records { true };
	//! Return at most this many highest record IDs per subscription, preserving record_count.
	[[= http::Minimum { 1 }]] http::possiblyMissing< std::int32_t > record_limit;
};

struct ListSubscriptionRecordsQuery
{
	//! Only this many records, the newest.
	[[= http::Minimum { 1 }]] http::possiblyMissing< std::int32_t > limit;
};

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/subscriptions"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Lists subscription groups with scheduling status and record counts. Set include_records to false to omit the record IDs."}]]
http::HTTPTask< http::JsonResult< std::vector< SubscriptionGroupResponse > > > listSubscriptions(
	db::DBContext& db, http::Query< ListSubscriptionsQuery > query );

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/subscriptions/{subscription_id}/records"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Lists the distinct records linked by a subscription, newest post first. With limit, lists only that many."}]]
[[= http::Validation< http::validation::PositiveInteger< SubscriptionID > >{"subscription_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< std::vector< RecordID > > > listSubscriptionRecords(
	db::DBContext& db, http::RequestContext context, http::Query< ListSubscriptionRecordsQuery > query );

[[nodiscard]] runtime::Task< http::SSEInitialEvent > downloadListsEvent(
	db::DBContext& db,
	bool replace_sessions,
	std::vector< DownloadSessionID > sessions,
	bool replace_groups,
	std::vector< SubscriptionID > subscriptions );

[[nodiscard]] runtime::Task< std::vector< SubscriptionGroupResponse > > subscriptionSnapshot( db::DBContext& db );
[[nodiscard]] runtime::Task< std::vector< DownloaderSessionStatusResponse > > sessionSnapshot(
	db::DBContext& db,
	std::optional< std::vector< DownloadSessionID > > ids );

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/subscriptions/{subscription_id}/errors"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Lists failed work items from the subscription's download session. Returns an empty list if it has no session."}]]
[[= http::Validation< http::validation::PositiveInteger< SubscriptionID > >{"subscription_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< std::vector< db::DownloadSessionError > > >
listSubscriptionErrors( db::DBContext& db, http::RequestContext context );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/subscriptions/{subscription_id}/run"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Queues a subscription check and clears its dead status. Set force_sync to run it in first-sync mode."}]]
[[= http::Validation< http::validation::PositiveInteger< SubscriptionID > >{"subscription_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< std::variant< http::EmptyResponse< 202 >, http::Response > >
runSubscription( http::RequestContext context, http::Query< RunSubscriptionQuery > query );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/subscriptions/{subscription_id}/update"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Enables, disables, or changes the generator parameters of a subscription. Changing the parameters restarts its first sync."}]]
[[= http::Validation< http::validation::PositiveInteger< SubscriptionID > >{"subscription_id"}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > >
updateSubscription( http::RequestContext context, http::JsonBody< UpdateSubscriptionRequest > body );

[[= http::Endpoint{proxygen::HTTPMethod::DELETE, "/subscriptions/{subscription_id}/delete"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Deletes an idle subscription and its download session. Imported records are kept."}]]
[[= http::Validation< http::validation::PositiveInteger< SubscriptionID > >{"subscription_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > >
deleteSubscription( http::RequestContext context );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/subscriptions/groups/create"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Creates a subscription group for one generator. site_id is required when the generator supports more than one site."}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< http::JsonResult< CreatedSubscriptionGroupResponse, 201 > >
createSubscriptionGroup( http::JsonBody< CreateSubscriptionGroupRequest > body );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/subscriptions/groups/{group_id}/update"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Validation< http::validation::PositiveInteger< SubscriptionGroupID > >{"group_id"}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > >
updateSubscriptionGroup( http::RequestContext context, http::JsonBody< UpdateSubscriptionGroupRequest > body );

[[= http::Endpoint{proxygen::HTTPMethod::DELETE, "/subscriptions/groups/{group_id}/delete"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Deletes a subscription group, its subscriptions, and their download sessions. Imported records are kept. Fails while any of its subscriptions is running."}]]
[[= http::Validation< http::validation::PositiveInteger< SubscriptionGroupID > >{"group_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > >
deleteSubscriptionGroup( http::RequestContext context );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/subscriptions/groups/{group_id}/add"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Adds a subscription to a group. The parameters are checked against the group's generator."}]]
[[= http::Validation< http::validation::PositiveInteger< SubscriptionGroupID > >{"group_id"}]]
[[= http::Output< http::ErrorResponse >{400}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{503}]]
http::HTTPTask< http::JsonResult< CreatedSubscriptionResponse, 201 > >
addSubscription( http::RequestContext context, http::JsonBody< AddSubscriptionRequest > body );

[[= http::Endpoint{proxygen::HTTPMethod::GET, "/subscriptions/recommendations"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Lists subscriptions that files downloaded outside a subscription recommended, most recommending records first. A recommendation that an existing subscription in a group for its generator and site covers is left out."}]]
http::HTTPTask< http::JsonResult< std::vector< SubscriptionRecommendationResponse > > >
listSubscriptionRecommendations( db::DBContext& db, http::Query< ListSubscriptionRecommendationsQuery > query );

[[= http::Endpoint{proxygen::HTTPMethod::POST, "/subscriptions/recommendations/{recommendation_id}/update"}]]
[[= http::Group{"Subscriptions"}]]
[[= http::Description{"Disables or enables a subscription recommendation. Disabled recommendations are listed only with include_disabled."}]]
[[= http::Validation< http::validation::PositiveInteger< SubscriptionRecommendationID > >{"recommendation_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< std::variant< http::EmptyResponse< 204 >, http::Response > >
updateSubscriptionRecommendation(
	db::DBContext& db,
	http::RequestContext context,
	http::JsonBody< UpdateSubscriptionRecommendationRequest > body );
// clang-format on

} // namespace idhan::httpapi
