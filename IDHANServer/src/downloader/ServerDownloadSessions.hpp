#pragma once

#include <folly/coro/AsyncScope.h>
#include <json/json.h>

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

struct CreatedDownloadSession
{
	DownloadSessionID id;
	std::string name;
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
	runtime::Task<> start( std::span< db::PendingDownloadUrl > urls );
	runtime::Task<> run( DownloadSessionID id, std::shared_ptr< Session > session );
	runtime::Task<> enqueue( const std::shared_ptr< Session >& session, db::PendingDownloadUrl url );
	runtime::Task<> follow(
		std::weak_ptr< Session > session,
		DownloadSessionID id,
		SessionUrlID parent,
		std::string url,
		Json::Value tags );
	runtime::Task<> finish( DownloadSessionID session, SessionUrlID url, folly::Try< bool > result );
	runtime::Task<> stopAdmission();
	runtime::Task< std::optional< CreatedDownloadSession > > createOnExecutor(
		std::optional< std::string > name,
		std::vector< std::string > urls );

  public:

	ServerDownloadSessions( db::DBContext& db, std::filesystem::path parser_dir, js::JSExecutors executors );
	~ServerDownloadSessions();

	void restoreSync();
	void stopAdmissionSync();
	[[nodiscard]] runtime::Task< std::optional< CreatedDownloadSession > > create(
		std::optional< std::string > name,
		std::vector< std::string > urls );
};

} // namespace idhan::downloader
