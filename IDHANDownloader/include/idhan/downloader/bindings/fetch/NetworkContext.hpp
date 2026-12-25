#pragma once

#include <curl/curl.h>
#include <folly/coro/Task.h>
#include <folly/io/async/ScopedEventBaseThread.h>
#include <json/json.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "HostLanes.hpp"
#include "ResponseBody.hpp"
#include "idhan/downloader/BrowserCookies.hpp"
#include "idhan/downloader/ProgressObserver.hpp"

namespace idhan::network
{

class RequestDeferred final : public std::runtime_error
{
  public:

	RequestDeferred() : std::runtime_error { "Host is cooling down during downloader shutdown" } {}
};

class NetworkContext : public std::enable_shared_from_this< NetworkContext >
{
  public:

	// A body chunk contributes bytes. An ended attempt contributes its outcome, even on retry.
	struct NetworkSample
	{
		std::size_t bytes {};
		long status {};
		std::int64_t duration_ms {};
		bool failed {};
		bool canceled {};
	};

	using BandwidthObserver = std::function< void( const std::string&, NetworkSample ) >;
	using UserAgentOverrides = std::map< std::string, std::string, std::less<> >;

	struct ConnectionLimits
	{
		long per_host {};
		long total {};
	};

	struct Request
	{
		std::string url;
		std::string method { "GET" };
		std::vector< std::pair< std::string, std::string > > headers {};
		std::vector< std::byte > body {};
		std::shared_ptr< downloader::BrowserCookies > browser_cookies {};
		downloader::ProgressObserver progress {};
		bool file_download {};
		bool preserve_user_agent {};

		[[nodiscard]] bool hasHeader( std::string_view name ) const;
	};

	struct Response
	{
		long status {};
		std::string status_text {};
		std::string url {};
		std::vector< std::pair< std::string, std::string > > headers {};
		std::shared_ptr< ResponseBody > body { std::make_shared< ResponseBody >() };
	};

	NetworkContext();
	explicit NetworkContext( ConnectionLimits limits );
	~NetworkContext();

	NetworkContext( const NetworkContext& ) = delete;
	NetworkContext& operator=( const NetworkContext& ) = delete;

	folly::coro::Task< std::expected< Response, std::string > > get( std::string url );
	folly::coro::Task< std::expected< Response, std::string > > request( Request request );

	void setBandwidthObserver( BandwidthObserver observer );
	void setStatsObserver( downloader::ProgressObserver observer );
	void setHostLanes( HostLanes lanes );
	void addHostLanes( HostLanes lanes );
	//! Keyed by normalized hostname; a key also covers its subdomains, and the longest match wins.
	void setUserAgentOverrides( UserAgentOverrides overrides );
	void setDefaultUserAgent( std::string user_agent );
	void setDraining( bool draining );
	[[nodiscard]] Json::Value snapshotHostLanes();
	void restoreHostLanes( const Json::Value& state );
	void shutdown();

  private:

	class CurlGlobal;
	struct HostLane;
	struct Socket;
	struct Timer;
	struct Transfer;

	static std::shared_ptr< CurlGlobal > curlGlobal();
	folly::EventBase* loop();
	template < typename Work >
	void runOnLoop( Work&& work );
	CURLMcode configure( ConnectionLimits limits );
	static CURLcode configure( Transfer& transfer );
	static int updateSocket( CURL*, curl_socket_t fd, int action, void* data, void* ) noexcept;
	static int updateTimer( CURLM*, long delay_ms, void* data ) noexcept;
	static std::size_t writeBody( char* bytes, std::size_t size, std::size_t count, void* data ) noexcept;
	static std::size_t writeHeader( char* bytes, std::size_t size, std::size_t count, void* data ) noexcept;
	void enqueue( const std::shared_ptr< Transfer >& transfer ) noexcept;
	void advance( HostLane& lane ) noexcept;
	void refreshHostLanes();
	[[nodiscard]] std::optional< std::string > userAgentOverride( std::string_view hostname ) const;
	[[nodiscard]] std::string userAgentFor( const Transfer& transfer, const HostLanePolicy& policy ) const;
	void reportStats() const noexcept;
	[[nodiscard]] bool record( HostLane& lane, const std::shared_ptr< Transfer >& transfer ) noexcept;
	void abandon( HostLane& lane ) noexcept;
	void cancel( const std::shared_ptr< Transfer >& transfer );
	[[nodiscard]] bool start( const std::shared_ptr< Transfer >& transfer ) noexcept;
	static void finish( const std::shared_ptr< Transfer >& transfer, CURLcode result );
	void remove( const std::shared_ptr< Transfer >& transfer, CURLcode result );
	void drive( curl_socket_t socket, int events ) noexcept;
	void close( CURLcode result );

	std::shared_ptr< CurlGlobal > m_global;
	std::unique_ptr< Timer > m_timer {};
	CURLM* m_multi {};
	std::unordered_map< curl_socket_t, std::unique_ptr< Socket > > m_sockets;
	std::unordered_map< CURL*, std::shared_ptr< Transfer > > m_active;
	std::unordered_map< std::string, std::unique_ptr< HostLane > > m_lanes;
	HostLanes m_host_lanes {};
	UserAgentOverrides m_user_agent_overrides {};
	std::string m_default_user_agent { "IDHANDownloader" };
	ConnectionLimits m_connection_limits;
	BandwidthObserver m_bandwidth {};
	downloader::ProgressObserver m_stats {};
	bool m_draining {};
	folly::ScopedEventBaseThread m_event_base { "DownloaderCurl" };
};

void deinit();
std::shared_ptr< NetworkContext > ctx();

} // namespace idhan::network
