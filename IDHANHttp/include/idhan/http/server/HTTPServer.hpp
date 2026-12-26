#pragma once
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <proxygen/lib/http/coro/HTTPCoroSession.h>
#include <proxygen/lib/http/coro/server/HTTPServer.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "idhan/http/routing/RouteRegistry.hpp"
#include "idhan/http/server/HTTPConfig.hpp"

namespace idhan::http
{
class HTTPServer final : public proxygen::coro::HTTPHandler
{
	HTTPConfig m_config;
	RouteRegistry m_routes;
	runtime::DrainRegistry m_drain;
	folly::CPUThreadPoolExecutor m_body_executor { 2 };
	std::optional< proxygen::coro::HTTPServer > m_server;
	std::thread m_thread;
	std::atomic< RequestID > m_next_request_id { 1 };
	std::mutex m_websocket_mutex;
	std::vector< std::weak_ptr< WebSocketConnection > > m_websockets;
	std::uint16_t m_port {};
	bool m_started { false };

	[[nodiscard]] HTTPTask< proxygen::coro::HTTPSourceHolder > handleMatched(
		RouteMatch match,
		std::unique_ptr< proxygen::HTTPMessage > request,
		RequestParameters parameters,
		proxygen::coro::HTTPSourceHolder source,
		bool end_of_message );

	[[nodiscard]] HTTPTask< proxygen::coro::HTTPSourceHolder > acceptWebSocket(
		WebSocketHandler handler,
		RequestContext context,
		proxygen::coro::HTTPSourceHolder source,
		runtime::WorkRegistration work );

	void trackWebSocket( const std::shared_ptr< WebSocketConnection >& connection );
	void closeWebSockets();

  public:

	HTTPServer( HTTPConfig, RouteRegistry );
	~HTTPServer() override;
	HTTPServer( const HTTPServer& ) = delete;
	HTTPServer& operator=( const HTTPServer& ) = delete;
	void start();
	void stopAdmission();
	[[nodiscard]] HTTPTask<> drain();
	void stop();
	[[nodiscard]] std::uint16_t port() const noexcept;
	[[nodiscard]] HTTPTask< proxygen::coro::HTTPSourceHolder > handleRequest(
		folly::EventBase*,
		proxygen::coro::HTTPSessionContextPtr,
		proxygen::coro::HTTPSourceHolder ) override;
};
} // namespace idhan::http
