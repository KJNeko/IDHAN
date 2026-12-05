#pragma once

#include <folly/CancellationToken.h>
#include <folly/coro/AsyncScope.h>
#include <json/json.h>

#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "IDHANTypes.hpp"
#include "db/downloadSessions.hpp"
#include "db/subscriptions.hpp"
#include "idhan/downloader/Session.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::downloader
{

struct ServerParserValues;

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
	};

	db::DBContext& m_db;
	folly::Executor::KeepAlive< folly::SequencedExecutor > m_executor;
	Downloader m_downloader;
	std::shared_ptr< ServerParserValues > m_values;
	folly::coro::AsyncScope m_work;
	std::map< DownloadSessionID, ActiveSession > m_active;
	bool m_stopping {};
	folly::CancellationSource m_subscription_wake {};

	runtime::Task<> restore();
	runtime::Task<> checkSubscriptions( std::size_t limit );
	runtime::Task<> runSubscriptions( std::size_t limit );
	runtime::Task< db::SubscriptionRunRequest > requestSubscriptionOnExecutor( SubscriptionID id, bool force_sync );
	void schedule(
		std::span< db::PendingDownloadWork > work,
		std::optional< SubscriptionID > subscription = std::nullopt,
		bool subscription_check = false );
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
		Json::Value tags,
		Json::Value url_import );
	runtime::Task<> finish(
		DownloadSessionID session,
		SessionUrlID item,
		bool is_import,
		std::string_view operation,
		folly::Try< bool > result );
	runtime::Task<> stopAdmission();
	runtime::Task< std::optional< DownloadSessionID > > createOnExecutor( std::optional< std::string > name );

  public:

	ServerDownloadSessions( db::DBContext& db, std::filesystem::path parser_dir, js::JSExecutors executors );
	~ServerDownloadSessions();

	void restoreSync();
	void startSubscriptions( std::size_t limit );
	[[nodiscard]] runtime::Task< db::SubscriptionRunRequest > requestSubscription( SubscriptionID id, bool force_sync );
	void stopAdmissionSync();
	[[nodiscard]] runtime::Task< std::optional< DownloadSessionID > > create( std::optional< std::string > name );
	[[nodiscard]] runtime::Task< std::expected< void, AddDownloadWorkError > > addWork(
		DownloadSessionID id,
		std::vector< std::string > urls,
		std::vector< GeneratorRequest > generators );
	[[nodiscard]] runtime::Task< RetryDownloadWorkResult > retryWork( DownloadSessionID session, SessionUrlID id );
	[[nodiscard]] runtime::Task< std::vector< DownloadSessionID > > activeSessions() const;
	[[nodiscard]] runtime::Task< bool > isActive( DownloadSessionID id ) const;
	[[nodiscard]] runtime::Task< std::vector< SubscriptionID > > runningSubscriptions() const;
	[[nodiscard]] runtime::Task< std::vector< GeneratorInfo > > generators() const;
	[[nodiscard]] runtime::Task< std::string > urlComparisonKey( std::string url ) const;
};

} // namespace idhan::downloader
