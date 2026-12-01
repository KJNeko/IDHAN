#pragma once

#include <folly/coro/AsyncScope.h>
#include <folly/coro/Mutex.h>

#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "db/downloadSessions.hpp"

namespace idhan::downloader
{

enum class DownloadSessionAccess
{
	client,
	server
};

enum class DownloadSessionMutationError
{
	not_found,
	server_managed,
	unavailable
};

class DownloadService
{
	struct ManagedSession
	{
		std::shared_ptr< Session > queue;
		bool started {};
	};

	db::DBContext& m_db;
	std::shared_ptr< network::NetworkContext > m_network;
	Downloader m_downloader;
	std::shared_ptr< ParserHost > m_host;
	folly::coro::Mutex m_mutex;
	std::map< DownloadSessionID, ManagedSession > m_sessions;
	folly::coro::AsyncScope m_work;
	folly::Executor::KeepAlive<> m_executor;
	bool m_stopping {};

	SessionEntry entryFor( std::string url ) const;
	void schedule( DownloadSessionID id, std::vector< SessionEntry > entries );
	runtime::Task<> run( DownloadSessionID id, std::shared_ptr< Session > session );
	runtime::Task<> shutdown();
	runtime::Task< DownloadSessionInfo > createSession(
		std::optional< std::string > name, std::vector< std::string > urls, bool is_subscription );

  public:

	DownloadService(
		std::filesystem::path parser_dir,
		js::JSExecutors executors,
		std::shared_ptr< ParserHost > host,
		db::DBContext& db );

	~DownloadService();
	runtime::Task<> restore();
	[[nodiscard]] runtime::Task< DownloadSessionInfo > create(
		std::optional< std::string > name, std::vector< std::string > urls );
	[[nodiscard]] runtime::Task< DownloadSessionInfo > createSubscription(
		std::string name, std::vector< std::string > urls = {} );
	[[nodiscard]] runtime::Task< std::expected< std::size_t, DownloadSessionMutationError > > addUrls(
		DownloadSessionID id,
		std::vector< std::string > urls,
		DownloadSessionAccess access = DownloadSessionAccess::client );
	[[nodiscard]] runtime::Task< std::vector< DownloadSessionInfo > > list() const;
	[[nodiscard]] runtime::Task< std::optional< DownloadSessionStatus > > status( DownloadSessionID id ) const;
	[[nodiscard]] runtime::Task< std::expected< void, DownloadSessionMutationError > > remove(
		DownloadSessionID id,
		DownloadSessionAccess access = DownloadSessionAccess::client );
	void shutdownSync();
};

}
