#pragma once

#include <curl/curl.h>
#include <folly/coro/Task.h>
#include <folly/io/async/ScopedEventBaseThread.h>

#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "HostLanes.hpp"
#include "NetworkStatus.hpp"
#include "ResponseBody.hpp"

namespace idhan::network
{

class NetworkContext : public std::enable_shared_from_this< NetworkContext >
{
  public:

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
	};

	struct Response
	{
		long status {};
		std::string status_text;
		std::string url;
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
	using TransferListener = std::function< void( NetworkStatus::Transfer ) >;

	void setHostLanes( HostLanes lanes );
	void setTransferListener( TransferListener listener );
	[[nodiscard]] NetworkStatus status();
	void shutdown();

  private:

	class CurlGlobal;
	struct HostLane;
	struct Socket;
	struct Timer;
	struct Transfer;

	static std::shared_ptr< CurlGlobal > curlGlobal();
	folly::EventBase* loop();
	CURLMcode configure( ConnectionLimits limits );
	static CURLcode configure( Transfer& transfer );
	static int updateSocket( CURL*, curl_socket_t fd, int action, void* data, void* ) noexcept;
	static int updateTimer( CURLM*, long delay_ms, void* data ) noexcept;
	static std::size_t writeBody( char* bytes, std::size_t size, std::size_t count, void* data ) noexcept;
	static std::size_t writeHeader( char* bytes, std::size_t size, std::size_t count, void* data ) noexcept;
	void enqueue( const std::shared_ptr< Transfer >& transfer ) noexcept;
	void advance( HostLane& lane ) noexcept;
	[[nodiscard]] bool record( HostLane& lane, const std::shared_ptr< Transfer >& transfer ) noexcept;
	void abandon( HostLane& lane ) noexcept;
	void cancel( const std::shared_ptr< Transfer >& transfer );
	[[nodiscard]] bool start( const std::shared_ptr< Transfer >& transfer ) noexcept;
	static NetworkStatus::Transfer describe( const Transfer& transfer, NetworkStatus::Transfer::State state );
	void report( const Transfer& transfer, CURLcode result ) noexcept;
	static void finish( const std::shared_ptr< Transfer >& transfer, CURLcode result );
	void remove( const std::shared_ptr< Transfer >& transfer, CURLcode result );
	void drive( curl_socket_t socket, int events ) noexcept;
	void close( CURLcode result );

	std::shared_ptr< CurlGlobal > m_global;
	std::unique_ptr< Timer > m_timer;
	CURLM* m_multi {};
	std::unordered_map< curl_socket_t, std::unique_ptr< Socket > > m_sockets;
	std::unordered_map< CURL*, std::shared_ptr< Transfer > > m_active;
	std::unordered_map< std::string, std::unique_ptr< HostLane > > m_lanes;
	HostLanes m_host_lanes {};
	TransferListener m_transfer_listener {};
	folly::ScopedEventBaseThread m_event_base { "DownloaderCurl" };
};

void deinit();
std::shared_ptr< NetworkContext > ctx();

} // namespace idhan::network
