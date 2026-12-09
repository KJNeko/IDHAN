#pragma once
#include <folly/CancellationToken.h>
#include <folly/coro/UnboundedQueue.h>
#include <folly/io/IOBufQueue.h>
#include <proxygen/lib/http/coro/HTTPSourceHolder.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "idhan/http/response/Response.hpp"
#include "idhan/http/server/HTTPConfig.hpp"
#include "idhan/http/websocket/WebSocketFrame.hpp"
#include "idhan/runtime/Uuid.hpp"

namespace idhan::http
{

using WebSocketID = Uuid;

struct WebSocketOutboundFrame
{
	std::unique_ptr< folly::IOBuf > bytes;
	bool last;
};

class WebSocketConnection
{
  public:

	enum class State : std::uint8_t
	{
		open,
		closing,
		closed
	};

  private:

	enum class FrameOutcome : std::uint8_t
	{
		next_frame,
		message,
		finished
	};

	WebSocketID m_id;
	WebSocketLimits m_limits;
	proxygen::coro::HTTPSourceHolder m_ingress;
	folly::IOBufQueue m_ingress_buffer { folly::IOBufQueue::cacheChainLength() };
	bool m_ingress_finished { false };
	std::optional< WebSocketOpcode > m_fragment_opcode {};
	std::string m_fragments {};
	std::atomic< State > m_state { State::open };
	std::atomic_bool m_egress_ended { false };
	std::atomic_bool m_heard_from_peer { true };
	folly::coro::UnboundedQueue< WebSocketOutboundFrame, false, true > m_outbound {};
	folly::CancellationSource m_shutdown {};

	void enqueue( std::unique_ptr< folly::IOBuf > frame );
	void enqueueFinal( std::unique_ptr< folly::IOBuf > frame );
	void fail( const WebSocketFrameError& error );
	void markIngressFinished();
	[[nodiscard]] HTTPTask< bool > readIngress();
	[[nodiscard]] FrameOutcome handleFrame( WebSocketFrame frame, std::string& message );

  public:

	WebSocketConnection( proxygen::coro::HTTPSourceHolder ingress, WebSocketLimits limits );
	WebSocketConnection( const WebSocketConnection& ) = delete;
	WebSocketConnection& operator=( const WebSocketConnection& ) = delete;

	[[nodiscard]] WebSocketID id() const noexcept;
	[[nodiscard]] State state() const noexcept;

	bool sendText( std::string_view text );
	void close( WebSocketCloseCode code, std::string_view reason );

	[[nodiscard]] HTTPTask< std::optional< std::string > > receive();

	[[nodiscard]] HTTPTask<> heartbeat();

	[[nodiscard]] HTTPTask<> finish();

	[[nodiscard]] HTTPTask< WebSocketOutboundFrame > nextOutbound();

	void abandon() noexcept;
};

class WebSocket
{
	std::shared_ptr< WebSocketConnection > m_connection;

  public:

	explicit WebSocket( std::shared_ptr< WebSocketConnection > connection );

	[[nodiscard]] WebSocketID id() const noexcept;
	[[nodiscard]] HTTPTask< std::optional< std::string > > receive();
	bool sendText( std::string_view text );
	void close( WebSocketCloseCode code, std::string_view reason );
};

} // namespace idhan::http
