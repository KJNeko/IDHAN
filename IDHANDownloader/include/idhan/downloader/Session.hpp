#pragma once

#include <folly/coro/Baton.h>
#include <json/json.h>

#include <atomic>
#include <cstddef>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "Downloader.hpp"
#include "IDHANTypes.hpp"

namespace idhan::downloader
{

class FollowState;
class SessionPersistence;

struct SessionEntry
{
	std::string url;
	Json::Value tags;
	std::string normalized_url {};
	std::shared_ptr< FollowState > completion {};
	std::string parser {};
	std::string url_class {};
	std::string origin {};
	bool deferred {};
	DownloadSessionUrlID id {};
	DownloadSessionUrlID parent_id {};
	std::string comparison_key {};
	bool parser_discovered {};
};

struct SessionProgress
{
	std::size_t pending;
	std::size_t running;
	bool failed;
	Json::Value results;
	Json::Value urls;
};

class Session
{
	struct RunningUrl
	{
		std::string url;
		std::shared_ptr< FollowState > completion;
	};

	Downloader m_downloader;
	std::shared_ptr< SessionPersistence > m_persistence;
	mutable std::mutex m_mutex;
	std::deque< SessionEntry > m_pending;
	std::unordered_set< std::string > m_explored;
	std::map< DownloadSessionUrlID, RunningUrl > m_running;
	Json::Value m_urls { Json::arrayValue };
	std::shared_ptr< folly::coro::Baton > m_changed { std::make_shared< folly::coro::Baton >() };
	std::atomic_bool m_stopping {};
	std::atomic_bool m_failed {};

	friend class Downloader;

	void identify( SessionEntry& entry ) const;
	void track( SessionEntry& entry, const std::string_view status );
	Json::Value& url( DownloadSessionUrlID id );

  public:

	Session( Downloader downloader, std::vector< std::string > roots );
	Session( Downloader downloader, std::shared_ptr< SessionPersistence > persistence );

	[[nodiscard]] bool enqueue( SessionEntry entry );
	void schedule( SessionEntry entry );
	[[nodiscard]] std::optional< SessionEntry > claim();
	void requestStop();
	[[nodiscard]] bool hasPending() const;

	[[nodiscard]] bool failed() const noexcept { return m_failed; }

	void retainDeferred( SessionEntry entry, std::string_view error );
	void finish( const SessionEntry& entry, std::string_view status, std::string_view error = {} );
	[[nodiscard]] SessionProgress progress() const;
	[[nodiscard]] std::size_t exploredCount() const;
};

} // namespace idhan::downloader
