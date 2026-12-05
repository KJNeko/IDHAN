#pragma once

#include <folly/coro/AsyncScope.h>
#include <json/json.h>

#include <condition_variable>
#include <deque>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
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

enum class RetryDownloadUrlResult
{
	accepted,
	missing_url,
	not_failed,
	unavailable
};

class ServerDownloadSessions
{
	struct ActiveSession
	{
		std::shared_ptr< Session > session;
		std::optional< SubscriptionID > subscription;
	};

	db::DBContext& m_db;
	folly::Executor::KeepAlive< folly::SequencedExecutor > m_executor;
	Downloader m_downloader;
	std::shared_ptr< ServerParserValues > m_values;
	folly::coro::AsyncScope m_work;
	std::map< DownloadSessionID, ActiveSession > m_active;
	std::deque< std::vector< db::PendingDownloadWork > > m_restored_subscriptions {};
	bool m_stopping {};
	std::mutex m_subscription_mutex {};
	std::condition_variable_any m_subscription_wake {};
	bool m_subscription_requested {};
	std::jthread m_subscription_thread {};

	runtime::Task<> restore();
	runtime::Task<> checkSubscriptions( std::size_t limit );
	runtime::Task< db::SubscriptionRunRequest > requestSubscriptionOnExecutor( SubscriptionID id );
	void schedule(
		std::span< db::PendingDownloadWork > work,
		std::optional< SubscriptionID > subscription = std::nullopt );
	[[nodiscard]] std::vector< SubscriptionID > runningSubscriptionsOnExecutor() const;
	runtime::Task<> run( DownloadSessionID id, std::shared_ptr< Session > session );
	[[nodiscard]] SessionEntry makeEntry( const std::shared_ptr< Session >& session, db::PendingDownloadWork work );
	runtime::Task< std::expected< void, AddDownloadWorkError > > addWorkOnExecutor(
		DownloadSessionID id,
		std::vector< std::string > urls,
		std::vector< GeneratorRequest > generators );
	runtime::Task< RetryDownloadUrlResult > retryUrlOnExecutor( DownloadSessionID session, SessionUrlID id );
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
	[[nodiscard]] runtime::Task< db::SubscriptionRunRequest > requestSubscription( SubscriptionID id );
	void stopAdmissionSync();
	[[nodiscard]] runtime::Task< std::optional< DownloadSessionID > > create( std::optional< std::string > name );
	[[nodiscard]] runtime::Task< std::expected< void, AddDownloadWorkError > > addWork(
		DownloadSessionID id,
		std::vector< std::string > urls,
		std::vector< GeneratorRequest > generators );
	[[nodiscard]] runtime::Task< RetryDownloadUrlResult > retryUrl( DownloadSessionID session, SessionUrlID id );
	[[nodiscard]] runtime::Task< std::vector< DownloadSessionID > > activeSessions() const;
	[[nodiscard]] runtime::Task< bool > isActive( DownloadSessionID id ) const;
	[[nodiscard]] runtime::Task< std::vector< SubscriptionID > > runningSubscriptions() const;
	[[nodiscard]] runtime::Task< std::vector< GeneratorInfo > > generators() const;
};

} // namespace idhan::downloader
