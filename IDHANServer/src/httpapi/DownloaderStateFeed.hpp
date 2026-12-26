#pragma once

#include <folly/coro/Mutex.h>
#include <json/json.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "EventSessions.hpp"
#include "IDHANTypes.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{
class DBContext;
}

namespace idhan::httpapi
{

struct SessionCounts
{
	std::int64_t pending {};
	std::int64_t running {};
	std::int64_t completed {};
	std::int64_t failed {};
	std::int64_t canceled {};
	std::int64_t skipped {};
	std::int64_t unavailable {};
	std::int64_t unresolved {};

	bool operator==( const SessionCounts& ) const = default;
};

struct CachedSession
{
	std::string name;
	bool is_subscription {};
	bool active {};
	SessionCounts counts {};
};

struct GroupSettings
{
	std::string name;
	std::string generator;
	std::optional< std::string > site_id;
	std::int64_t interval_seconds {};
	std::int64_t min_interval_seconds {};
	std::int64_t max_interval_seconds {};
	std::int32_t target_files_per_check {};
	std::int32_t max_running {};
	std::int64_t idle_seconds {};
	std::int32_t death_post_count {};
	std::int64_t death_period_seconds {};
	std::optional< std::int64_t > idle_until;
	bool enabled {};

	bool operator==( const GroupSettings& ) const = default;
};

struct GroupCounts
{
	std::int64_t total {};
	std::int64_t running {};
	std::int64_t queued {};
	std::int64_t failed {};
	std::int64_t dead {};
	std::int64_t disabled {};
	std::optional< std::int64_t > last_finished_at {};

	bool operator==( const GroupCounts& ) const = default;
};

struct CachedSubscription
{
	std::string parameters;
	bool enabled {};
	bool dead {};
	bool active {};
	bool pending {};
	std::optional< DownloadSessionID > session_id;
	std::optional< std::int64_t > last_finished_at;
	std::optional< std::string > last_error;
	std::optional< double > seconds_per_post;
	std::optional< std::int64_t > rate_post_count;
	std::optional< std::int64_t > rate_window_seconds;
	std::optional< std::int64_t > last_imported_count;
	//! The newest post seen, in unix seconds; a subscription dies when this is too long ago.
	std::optional< std::int64_t > latest_post_at;
	//! Distinct records the subscription has linked.
	std::int64_t record_count {};
	std::int64_t record_size_bytes {};
	//! When the scheduler next runs it, in unix seconds.
	std::int64_t next_run_at {};

	bool operator==( const CachedSubscription& ) const = default;
};

struct CachedGroup
{
	GroupSettings settings;
	GroupCounts counts;
	std::map< SubscriptionID, CachedSubscription > subscriptions;
};

struct SessionChanges
{
	std::set< DownloadSessionID > sessions {};
	std::map< DownloadSessionID, std::set< SessionUrlID > > added_items {};
	std::map< DownloadSessionID, std::set< SessionUrlID > > changed_items {};
	bool replace {};

	[[nodiscard]] bool empty() const noexcept
	{
		return sessions.empty() && added_items.empty() && changed_items.empty() && !replace;
	}
};

class DownloaderStateFeed
{
	folly::coro::Mutex m_mutex;

	std::atomic< bool > m_subscriptions_stale;
	std::map< SubscriptionGroupID, CachedGroup > m_groups;

	std::atomic< bool > m_sessions_stale;
	std::map< DownloadSessionID, CachedSession > m_sessions;

	std::mutex m_worker_mutex;
	std::string m_worker_stats;

	runtime::Task<> reloadSubscriptions( db::DBContext& db );
	runtime::Task<> reloadSessions( db::DBContext& db, SessionChanges changes );

  public:

	DownloaderStateFeed();

	static DownloaderStateFeed& global();

	void invalidate() noexcept;
	runtime::Task<> refreshSubscriptions( db::DBContext& db );
	runtime::Task<> refreshSubscriptionTotals( db::DBContext& db, std::vector< SubscriptionID > ids );
	runtime::Task<> refreshSessions( db::DBContext& db, SessionChanges changes );
	void publishSubscriptionRecord( DownloadSessionID session, SubscriptionID subscription, RecordID record );
	void publishWorkerStats( const Json::Value& stats );

	//! Returns an error message when a scoped entity does not exist.
	runtime::Task< std::optional< std::string > > subscribe(
		db::DBContext& db,
		EventSessionState& state,
		std::set< EventTarget > targets );
};

} // namespace idhan::httpapi
