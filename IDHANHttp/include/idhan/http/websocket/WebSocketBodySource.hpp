#pragma once
#include <proxygen/lib/http/coro/HTTPSource.h>

#include <memory>

#include "idhan/http/websocket/WebSocket.hpp"

namespace idhan::http
{

class WebSocketBodySource final : public proxygen::coro::HTTPSource
{
	std::shared_ptr< WebSocketConnection > m_connection;

  public:

	explicit WebSocketBodySource( std::shared_ptr< WebSocketConnection > connection );
	~WebSocketBodySource() override = default;
	[[nodiscard]] folly::coro::Task< proxygen::coro::HTTPHeaderEvent > readHeaderEvent() override;
	[[nodiscard]] folly::coro::Task< proxygen::coro::HTTPBodyEvent > readBodyEvent( std::uint32_t max ) override;
	void stopReading( folly::Optional< const proxygen::coro::HTTPErrorCode > = folly::none ) noexcept override;
};

} // namespace idhan::http
