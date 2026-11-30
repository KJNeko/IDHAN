#pragma once

#include <folly/coro/AsyncScope.h>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "IDHANTypes.hpp"
#include "Session.hpp"

namespace idhan::downloader
{

struct DownloadSessionInfo
{
	DownloadSessionID id;
	std::string name;
	bool is_subscription {};
};

struct DownloadSessionStatus
{
	DownloadSessionInfo info;
	SessionProgress progress;
};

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
		std::string name;
		std::shared_ptr< Session > queue;
		bool is_subscription {};
		bool started {};
	};

	std::shared_ptr< network::NetworkContext > m_network;
	Downloader m_downloader;
	std::shared_ptr< ParserHost > m_host;
	std::filesystem::path m_queue_path;
	mutable std::mutex m_mutex;
	std::map< DownloadSessionID, ManagedSession > m_sessions;
	DownloadSessionID m_next_id { 1 };
	folly::coro::AsyncScope m_work;
	folly::Executor::KeepAlive<> m_executor;
	bool m_stopping {};

	void start( DownloadSessionID id, ManagedSession& session );
	folly::coro::Task<> run( DownloadSessionID id, std::shared_ptr< Session > session );
	DownloadSessionInfo createSession( std::string name, std::vector< std::string > urls, bool is_subscription );

  public:

	DownloadService(
		std::filesystem::path parser_dir,
		std::filesystem::path queue_path,
		js::JSExecutors executors,
		std::shared_ptr< ParserHost > host );

	~DownloadService();
	void submit( std::vector< std::string > urls );
	[[nodiscard]] DownloadSessionInfo create( std::string name, std::vector< std::string > urls );
	[[nodiscard]] DownloadSessionInfo createSubscription( std::string name, std::vector< std::string > urls = {} );
	[[nodiscard]] std::expected< std::size_t, DownloadSessionMutationError > addUrls(
		DownloadSessionID id,
		std::vector< std::string > urls,
		DownloadSessionAccess access = DownloadSessionAccess::client );
	[[nodiscard]] std::vector< DownloadSessionInfo > list() const;
	[[nodiscard]] std::optional< DownloadSessionStatus > status( DownloadSessionID id ) const;
	[[nodiscard]] std::expected< void, DownloadSessionMutationError > remove(
		DownloadSessionID id,
		DownloadSessionAccess access = DownloadSessionAccess::client );
	void shutdownSync();
};

} // namespace idhan::downloader
