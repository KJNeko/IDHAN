#pragma once

#include <folly/coro/Baton.h>
#include <json/json.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "Downloader.hpp"

namespace idhan::downloader
{

class FollowState;

struct SessionEntry
{
	std::string url;
	Json::Value tags;
	std::string normalized_url {};
	std::shared_ptr< FollowState > completion {};
	std::string parser {};
	std::string url_class {};
	std::string origin {};
	bool unavailable {};
};

class Session
{
	Downloader m_downloader;
	mutable std::mutex m_mutex;
	std::deque< SessionEntry > m_pending;
	std::unordered_set< std::string > m_explored;
	std::unordered_set< std::string > m_running;
	std::shared_ptr< folly::coro::Baton > m_changed { std::make_shared< folly::coro::Baton >() };
	std::atomic_bool m_stopping {};
	std::atomic_bool m_failed {};

	friend class Downloader;

  public:

	Session( Downloader downloader, std::vector< std::string > roots );

	[[nodiscard]] bool enqueue( SessionEntry entry );
	[[nodiscard]] std::optional< SessionEntry > claim();
	void requestStop();
	[[nodiscard]] bool hasPending() const;

	[[nodiscard]] bool failed() const noexcept { return m_failed; }

	void retainUnavailable( SessionEntry entry );
	[[nodiscard]] Json::Value snapshot() const;
	[[nodiscard]] static std::shared_ptr< Session > restore( Downloader downloader, const Json::Value& data );
	[[nodiscard]] std::size_t exploredCount() const;
};

} // namespace idhan::downloader
