#pragma once

#include <folly/coro/Baton.h>
#include <folly/coro/Task.h>
#include <json/json.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "IDHANTypes.hpp"

namespace idhan::downloader
{

struct ImportOutcome;
class SessionPersistence;

class FollowState
{
	std::mutex m_mutex;
	Json::Value m_imports { Json::arrayValue };
	std::optional< Json::Value > m_result;
	std::unique_ptr< folly::coro::Baton > m_ready;
	std::weak_ptr< folly::coro::Baton > m_queue_changed;
	std::atomic_bool m_awaited {};
	std::size_t m_pending_work {};
	std::shared_ptr< folly::coro::Baton > m_work_ready;
	std::string m_work_error;
	std::shared_ptr< SessionPersistence > m_persistence;
	DownloadSessionUrlID m_id {};

  public:

	explicit FollowState( std::weak_ptr< folly::coro::Baton > queue_changed );
	[[nodiscard]] bool awaited() const noexcept;
	void markAwaited();
	void beginWork();
	[[nodiscard]] bool tryBeginWork();
	void endWork();
	void failWork( std::string error );
	folly::coro::Task< std::string > waitForWork();
	void setPersistence( std::shared_ptr< SessionPersistence > persistence, DownloadSessionUrlID id );
	folly::coro::Task<> commitImport( const ImportOutcome& outcome );
	folly::coro::Task<> selectParser( std::string parser, std::string url_class, std::string origin );
	void imported( const ImportOutcome& outcome );
	void finish( std::string_view status, std::string_view error = {} );
	[[nodiscard]] Json::Value imports();
	folly::coro::Task< Json::Value > wait();
};

} // namespace idhan::downloader
