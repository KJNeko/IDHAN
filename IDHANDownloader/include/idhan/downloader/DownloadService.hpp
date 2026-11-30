#pragma once

#include <folly/coro/AsyncScope.h>

#include <filesystem>
#include <memory>
#include <mutex>
#include <vector>

#include "Downloader.hpp"

namespace idhan::downloader
{

class DownloadService
{
	std::shared_ptr< network::NetworkContext > m_network;
	Downloader m_downloader;
	std::shared_ptr< ParserHost > m_host;
	std::filesystem::path m_queue_path;
	std::mutex m_mutex;
	std::vector< std::shared_ptr< Session > > m_sessions;
	folly::coro::AsyncScope m_work;
	folly::Executor::KeepAlive<> m_executor;
	bool m_stopping {};

	void start( std::shared_ptr< Session > session );
	folly::coro::Task<> run( std::shared_ptr< Session > session );

  public:

	DownloadService(
		std::filesystem::path parser_dir,
		std::filesystem::path queue_path,
		js::JSExecutors executors,
		std::shared_ptr< ParserHost > host );

	~DownloadService();
	void submit( std::vector< std::string > urls );
	void shutdownSync();
};

} // namespace idhan::downloader
