#pragma once

#include <folly/coro/Baton.h>
#include <folly/coro/Task.h>
#include <json/json.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>

namespace idhan::downloader
{

struct ImportOutcome;

class FollowState
{
	std::mutex m_mutex;
	Json::Value m_imports { Json::arrayValue };
	std::optional< Json::Value > m_result;
	std::unique_ptr< folly::coro::Baton > m_ready;
	std::weak_ptr< folly::coro::Baton > m_queue_changed;
	std::atomic_bool m_awaited {};
	std::size_t m_pending_imports {};
	folly::coro::Baton m_imports_ready;

  public:

	explicit FollowState( std::weak_ptr< folly::coro::Baton > queue_changed );
	[[nodiscard]] bool awaited() const noexcept;
	void markAwaited();
	void beginImport();
	void endImport();
	folly::coro::Task<> waitImports();
	void imported( const ImportOutcome& outcome );
	void finish( std::string_view status, std::string_view error = {} );
	[[nodiscard]] Json::Value result();
	folly::coro::Task< Json::Value > wait();
};

} // namespace idhan::downloader
