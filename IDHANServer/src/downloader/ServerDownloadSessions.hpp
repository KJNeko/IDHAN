#pragma once

#include <folly/CancellationToken.h>
#include <folly/coro/AsyncScope.h>
#include <json/json.h>

#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "IDHANTypes.hpp"
#include "db/downloadSessions.hpp"
#include "db/subscriptions.hpp"
#include "idhan/downloader/Session.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::downloader
{

[[nodiscard]] inline bool isBlank( const std::string_view text ) noexcept
{
	return text.find_first_not_of( " \t\r\n" ) == std::string_view::npos;
}

struct ServerParserValues;
class DownloaderStats;
class QueuedImport;

enum class AddDownloadWorkError
{
	missing_session,
	unavailable
};

enum class RetryDownloadWorkResult
{
	accepted,
	missing_item,
	not_retryable,
	unavailable
};

class ServerDownloadSessions
{
	struct ActiveSession
	{
		std::shared_ptr< Session > session;
		std::optional< SubscriptionID > subscription;
		bool subscription_check {};
		std::optional< db::SubscriptionRunCounts > subscription_run {};
	};

	db::DBContext& m_db;
	folly::Executor::KeepAlive< folly::SequencedExecutor > m_executor;
	Downloader m_downloader;
	std::shared_ptr< ServerParserValues > m_values;
	std::shared_ptr< DownloaderStats > m_stats;
	std::mutex m_imports_mutex {};
	std::unordered_map< SessionUrlID, std::shared_ptr< QueuedImport > > m_imports {};
	folly::coro::AsyncScope m_work;
	std::map< DownloadSessionID, ActiveSession > m_active;
	bool m_stopping {};
	folly::CancellationSource m_subscription_wake {};

	runtime::Task<> restore();
	runtime::Task<> checkSubscriptions();
	runtime::Task<> publishSubscriptionProgress();
	runtime::Task<> runSubscriptions();
	runtime::Task< db::SubscriptionRunRequest > requestSubscriptionOnExecutor( SubscriptionID id, bool force_sync );
	void schedule(
		std::span< db::PendingDownloadWork > work,
		std::optional< SubscriptionID > subscription = std::nullopt,
		bool subscription_check = false,
		std::optional< db::SubscriptionRunCounts > subscription_run = std::nullopt );
	[[nodiscard]] std::vector< SubscriptionID > runningSubscriptionsOnExecutor() const;
	runtime::Task<> run( DownloadSessionID id, std::shared_ptr< Session > session );
	[[nodiscard]] SessionEntry makeEntry( const std::shared_ptr< Session >& session, db::PendingDownloadWork work );
	runtime::Task< std::expected< void, AddDownloadWorkError > > addWorkOnExecutor(
		DownloadSessionID id,
		std::vector< std::string > urls,
		std::vector< GeneratorRequest > generators );
	runtime::Task< RetryDownloadWorkResult > retryWorkOnExecutor( DownloadSessionID session, SessionUrlID id );
	runtime::Task<> follow(
		std::weak_ptr< Session > session,
		DownloadSessionID id,
		SessionUrlID parent,
		std::string url,
		Json::Value tags );
	runtime::Task< std::shared_ptr< QueuedImport > > queueImport(
		std::weak_ptr< Session > session,
		DownloadSessionID id,
		SessionUrlID parent,
		std::string url,
		Json::Value tags,
		Json::Value url_import );
	runtime::Task<> finish(
		DownloadSessionID session,
		SessionUrlID item,
		std::shared_ptr< QueuedImport > queued,
		std::string_view operation,
		std::string_view stage,
		folly::Try< bool > result );
	runtime::Task<> stopAdmission();
	runtime::Task< std::optional< DownloadSessionID > > createOnExecutor( std::optional< std::string > name );
	runtime::Task< bool > submitUrlOnExecutor( std::string url );
	runtime::Task< db::DownloadRemoval > deleteSessionOnExecutor( DownloadSessionID id );
	void requireSubscriptionOrigin( std::string_view generator, std::string_view origin ) const;
	[[nodiscard]] std::string subscriptionParametersJson(
		const db::SubscriptionTarget& target,
		const GeneratorParameters& parameters ) const;
	runtime::Task< SubscriptionGroupID > createSubscriptionGroupOnExecutor( db::NewSubscriptionGroup group );
	runtime::Task< bool > updateSubscriptionGroupOnExecutor(
		SubscriptionGroupID id,
		db::SubscriptionGroupChanges changes );
	runtime::Task< db::DownloadRemoval > deleteSubscriptionGroupOnExecutor( SubscriptionGroupID id );
	runtime::Task< std::optional< SubscriptionID > > addSubscriptionOnExecutor(
		SubscriptionGroupID group,
		GeneratorParameters parameters,
		bool enabled );
	runtime::Task< db::SubscriptionChange > updateSubscriptionOnExecutor(
		SubscriptionID id,
		std::optional< GeneratorParameters > parameters,
		std::optional< bool > enabled );
	runtime::Task< db::DownloadRemoval > deleteSubscriptionOnExecutor( SubscriptionID id );

  public:

	ServerDownloadSessions( db::DBContext& db, std::shared_ptr< ParserRegistry > registry, js::JSExecutors executors );
	~ServerDownloadSessions();

	void restoreSync();
	void startSubscriptions();
	[[nodiscard]] runtime::Task<> reloadUserAgents();
	[[nodiscard]] runtime::Task< db::SubscriptionRunRequest > requestSubscription( SubscriptionID id, bool force_sync );
	void stopAdmissionSync();
	[[nodiscard]] runtime::Task< std::optional< DownloadSessionID > > create( std::optional< std::string > name );
	[[nodiscard]] runtime::Task< bool > submitUrl( std::string url );
	[[nodiscard]] runtime::Task< std::expected< void, AddDownloadWorkError > > addWork(
		DownloadSessionID id,
		std::vector< std::string > urls,
		std::vector< GeneratorRequest > generators );
	[[nodiscard]] runtime::Task< RetryDownloadWorkResult > retryWork( DownloadSessionID session, SessionUrlID id );
	[[nodiscard]] runtime::Task< db::DownloadRemoval > deleteSession( DownloadSessionID id );
	[[nodiscard]] runtime::Task< SubscriptionGroupID > createSubscriptionGroup( db::NewSubscriptionGroup group );
	[[nodiscard]] runtime::Task< bool > updateSubscriptionGroup(
		SubscriptionGroupID id,
		db::SubscriptionGroupChanges changes );
	[[nodiscard]] runtime::Task< db::DownloadRemoval > deleteSubscriptionGroup( SubscriptionGroupID id );
	[[nodiscard]] runtime::Task< std::optional< SubscriptionID > > addSubscription(
		SubscriptionGroupID group,
		GeneratorParameters parameters,
		bool enabled );
	[[nodiscard]] runtime::Task< db::SubscriptionChange > updateSubscription(
		SubscriptionID id,
		std::optional< GeneratorParameters > parameters,
		std::optional< bool > enabled );
	[[nodiscard]] runtime::Task< db::DownloadRemoval > deleteSubscription( SubscriptionID id );
	[[nodiscard]] runtime::Task< std::vector< DownloadSessionID > > activeSessions() const;
	[[nodiscard]] runtime::Task< bool > isActive( DownloadSessionID id ) const;
	[[nodiscard]] runtime::Task< std::vector< GeneratorInfo > > generators() const;
};

} // namespace idhan::downloader
