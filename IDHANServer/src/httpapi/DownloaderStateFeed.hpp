#pragma once

#include <folly/coro/Mutex.h>

#include <atomic>
#include <cstdint>
#include <map>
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

struct SubscriptionRunMarker
{
	SubscriptionGroupID group_id;
	bool active;
	std::optional< std::int64_t > last_finished_at;
	std::optional< std::string > last_error;
};

using SessionItems = std::map< SessionUrlID, std::string >;
using SessionItemChanges = std::map< DownloadSessionID, std::set< SessionUrlID > >;

class DownloaderStateFeed
{
	folly::coro::Mutex m_mutex;

	std::atomic< bool > m_subscriptions_stale;
	std::map< SubscriptionGroupID, std::string > m_group_summaries;
	std::map< SubscriptionGroupID, std::string > m_groups;
	std::map< SubscriptionID, SubscriptionRunMarker > m_runs;

	std::atomic< bool > m_sessions_stale;
	std::map< DownloadSessionID, std::string > m_session_summaries;
	std::map< DownloadSessionID, std::string > m_sessions;
	std::map< DownloadSessionID, SessionItems > m_session_items;

	runtime::Task<> reloadSubscriptions( db::DBContext& db );
	runtime::Task<> reloadSessions(
		db::DBContext& db,
		std::optional< std::vector< DownloadSessionID > > ids,
		SessionItemChanges changed_items,
		std::set< DownloadSessionID > reload_items );

  public:

	DownloaderStateFeed();

	static DownloaderStateFeed& global();

	void invalidate() noexcept;
	runtime::Task<> refreshSubscriptions( db::DBContext& db );
	runtime::Task<> refreshSessions(
		db::DBContext& db,
		std::vector< DownloadSessionID > ids,
		bool replace,
		SessionItemChanges changed_items,
		std::set< DownloadSessionID > reload_items );

	runtime::Task<> watchGroupList( db::DBContext& db, EventSessionState& state );
	runtime::Task< bool > watchGroup( db::DBContext& db, EventSessionState& state, SubscriptionGroupID id );
	runtime::Task<> watchSessionList( db::DBContext& db, EventSessionState& state );
	runtime::Task< bool > watchSession( db::DBContext& db, EventSessionState& state, DownloadSessionID id );
};

} // namespace idhan::httpapi
