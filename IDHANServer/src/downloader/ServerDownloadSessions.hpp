#pragma once

#include <folly/coro/AsyncScope.h>
#include <json/json.h>

#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "IDHANTypes.hpp"
#include "db/downloadSessions.hpp"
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
	db::DBContext& m_db;
	folly::Executor::KeepAlive< folly::SequencedExecutor > m_executor;
	Downloader m_downloader;
	std::shared_ptr< ServerParserValues > m_values;
	folly::coro::AsyncScope m_work;
	std::map< DownloadSessionID, std::shared_ptr< Session > > m_active;
	bool m_stopping {};

	runtime::Task<> restore();
	void schedule( std::span< db::PendingDownloadWork > work );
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
	runtime::Task<> finish( DownloadSessionID session, SessionUrlID url, bool is_import, folly::Try< bool > result );
	runtime::Task<> stopAdmission();
	runtime::Task< std::optional< DownloadSessionID > > createOnExecutor( std::optional< std::string > name );

  public:

	ServerDownloadSessions( db::DBContext& db, std::filesystem::path parser_dir, js::JSExecutors executors );
	~ServerDownloadSessions();

	void restoreSync();
	void stopAdmissionSync();
	[[nodiscard]] runtime::Task< std::optional< DownloadSessionID > > create( std::optional< std::string > name );
	[[nodiscard]] runtime::Task< std::expected< void, AddDownloadWorkError > > addWork(
		DownloadSessionID id,
		std::vector< std::string > urls,
		std::vector< GeneratorRequest > generators );
	[[nodiscard]] runtime::Task< RetryDownloadUrlResult > retryUrl( DownloadSessionID session, SessionUrlID id );
	[[nodiscard]] runtime::Task< std::vector< DownloadSessionID > > activeSessions() const;
	[[nodiscard]] runtime::Task< bool > isActive( DownloadSessionID id ) const;
	[[nodiscard]] runtime::Task< std::vector< GeneratorInfo > > generators() const;
};

} // namespace idhan::downloader
