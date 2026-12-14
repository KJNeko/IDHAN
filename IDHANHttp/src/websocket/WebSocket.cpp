#include "idhan/http/websocket/WebSocket.hpp"

#include <folly/coro/Sleep.h>
#include <folly/coro/WithCancellation.h>

#include <simdjson.h>
#include <utility>

namespace idhan::http
{

WebSocketConnection::WebSocketConnection( proxygen::coro::HTTPSourceHolder ingress, const WebSocketLimits limits ) :
  m_id( Uuid::random() ),
  m_limits( limits ),
  m_ingress( std::move( ingress ) )
{}

WebSocketID WebSocketConnection::id() const noexcept
{
	return m_id;
}

WebSocketConnection::State WebSocketConnection::state() const noexcept
{
	return m_state.load( std::memory_order_acquire );
}

void WebSocketConnection::enqueue( std::unique_ptr< folly::IOBuf > frame )
{
	if ( m_egress_ended.load( std::memory_order_acquire ) ) return;

	m_outbound.enqueue( WebSocketOutboundFrame { std::move( frame ), false } );
}

void WebSocketConnection::enqueueFinal( std::unique_ptr< folly::IOBuf > frame )
{
	if ( m_egress_ended.exchange( true, std::memory_order_acq_rel ) ) return;

	m_outbound.enqueue( WebSocketOutboundFrame { std::move( frame ), true } );
}

bool WebSocketConnection::sendText( const std::string_view text )
{
	if ( state() != State::open ) return false;

	enqueue( serializeServerFrame( WebSocketOpcode::text, text ) );
	return true;
}

void WebSocketConnection::close( const WebSocketCloseCode code, const std::string_view reason )
{
	auto expected { State::open };
	if ( !m_state.compare_exchange_strong( expected, State::closing, std::memory_order_acq_rel ) ) return;

	enqueueFinal( serializeCloseFrame( code, reason ) );
}

void WebSocketConnection::fail( const WebSocketFrameError& error )
{
	close( error.code, error.reason );
	markIngressFinished();
}

void WebSocketConnection::markIngressFinished()
{
	m_ingress_finished = true;
	m_state.store( State::closed, std::memory_order_release );
	enqueueFinal( nullptr );
}

HTTPTask< bool > WebSocketConnection::readIngress()
{
	if ( m_ingress_finished )
	{
		markIngressFinished();
		co_return false;
	}

	const auto& caller_token { co_await folly::coro::co_current_cancellation_token };
	const auto token { folly::cancellation_token_merge( caller_token, m_shutdown.getToken() ) };
	auto event {
		co_await folly::coro::co_awaitTry( folly::coro::co_withCancellation( token, m_ingress.readBodyEvent() ) )
	};
	if ( event.hasException() )
	{
		markIngressFinished();
		co_return false;
	}

	const bool has_body { event->eventType == proxygen::coro::HTTPBodyEvent::BODY && !event->event.body.empty() };
	if ( has_body ) m_ingress_buffer.append( event->event.body.move() );

	if ( event->eom ) m_ingress_finished = true;

	co_return true;
}

WebSocketConnection::FrameOutcome WebSocketConnection::handleFrame( WebSocketFrame frame, std::string& message )
{
	m_heard_from_peer.store( true, std::memory_order_relaxed );

	switch ( frame.opcode )
	{
		case WebSocketOpcode::ping:
			if ( state() == State::open ) enqueue( serializeServerFrame( WebSocketOpcode::pong, frame.payload ) );
			return FrameOutcome::next_frame;
		case WebSocketOpcode::pong:
			return FrameOutcome::next_frame;
		case WebSocketOpcode::close:
			{
				const auto received { parseClosePayload( frame.payload ) };
				if ( !received )
				{
					fail( received.error() );
					return FrameOutcome::finished;
				}

				auto expected { State::open };
				const bool peer_initiated {
					m_state.compare_exchange_strong( expected, State::closed, std::memory_order_acq_rel )
				};
				if ( peer_initiated ) enqueueFinal( serializeCloseFrame( received->code, {} ) );

				markIngressFinished();
				return FrameOutcome::finished;
			}
		case WebSocketOpcode::continuation:
		case WebSocketOpcode::text:
		case WebSocketOpcode::binary:
			break;
	}

	if ( state() != State::open ) return FrameOutcome::next_frame;

	const bool continuation { frame.opcode == WebSocketOpcode::continuation };
	if ( continuation != m_fragment_opcode.has_value() )
	{
		fail( WebSocketFrameError { WebSocketCloseCode::protocol_error, "Unexpected continuation state" } );
		return FrameOutcome::finished;
	}

	if ( frame.opcode == WebSocketOpcode::binary )
	{
		fail( WebSocketFrameError { WebSocketCloseCode::unsupported_data, "Only text messages are supported" } );
		return FrameOutcome::finished;
	}

	if ( m_fragments.size() + frame.payload.size() > m_limits.max_message_size )
	{
		fail( WebSocketFrameError { WebSocketCloseCode::message_too_big, "Message is too large" } );
		return FrameOutcome::finished;
	}

	if ( !continuation ) m_fragment_opcode = frame.opcode;
	m_fragments += frame.payload;
	if ( !frame.fin ) return FrameOutcome::next_frame;

	m_fragment_opcode.reset();
	message = std::exchange( m_fragments, {} );
	if ( !simdjson::validate_utf8( message ) )
	{
		fail( WebSocketFrameError { WebSocketCloseCode::invalid_payload, "Text message is not valid UTF-8" } );
		return FrameOutcome::finished;
	}

	return FrameOutcome::message;
}

HTTPTask< std::optional< std::string > > WebSocketConnection::receive()
{
	while ( state() != State::closed )
	{
		auto parsed { parseClientFrame( m_ingress_buffer, m_limits.max_message_size ) };
		if ( !parsed )
		{
			fail( parsed.error() );
			co_return std::nullopt;
		}

		if ( !parsed->has_value() )
		{
			if ( !co_await readIngress() ) co_return std::nullopt;

			continue;
		}

		std::string message {};
		const auto outcome { handleFrame( std::move( **parsed ), message ) };
		if ( outcome == FrameOutcome::message ) co_return message;
		if ( outcome == FrameOutcome::finished ) co_return std::nullopt;
	}

	co_return std::nullopt;
}

HTTPTask<> WebSocketConnection::heartbeat()
{
	const auto token { m_shutdown.getToken() };
	bool close_pending { false };
	while ( !token.isCancellationRequested() )
	{
		auto slept { co_await folly::coro::co_awaitTry(
			folly::coro::co_withCancellation( token, folly::coro::sleep( m_limits.ping_interval ) ) ) };
		if ( slept.hasException() ) co_return;

		const bool open { state() == State::open };
		const bool peer_silent { open && !m_heard_from_peer.exchange( false, std::memory_order_relaxed ) };
		const bool close_unanswered { !open && close_pending };

		if ( peer_silent || close_unanswered )
		{
			close( WebSocketCloseCode::going_away, "Peer stopped responding" );
			m_shutdown.requestCancellation();
			co_return;
		}

		if ( open )
			enqueue( serializeServerFrame( WebSocketOpcode::ping, {} ) );
		else
			close_pending = true;
	}
}

HTTPTask<> WebSocketConnection::finish()
{
	close( WebSocketCloseCode::normal, {} );
	while ( co_await receive() )
	{}

	m_shutdown.requestCancellation();
}

HTTPTask< WebSocketOutboundFrame > WebSocketConnection::nextOutbound()
{
	co_return co_await m_outbound.dequeue();
}

void WebSocketConnection::abandon() noexcept
{
	m_egress_ended.store( true, std::memory_order_release );
	m_state.store( State::closed, std::memory_order_release );
	m_shutdown.requestCancellation();
}

WebSocket::WebSocket( std::shared_ptr< WebSocketConnection > connection ) : m_connection( std::move( connection ) )
{}

WebSocketID WebSocket::id() const noexcept
{
	return m_connection->id();
}

HTTPTask< std::optional< std::string > > WebSocket::receive()
{
	return m_connection->receive();
}

bool WebSocket::sendText( const std::string_view text )
{
	return m_connection->sendText( text );
}

void WebSocket::close( const WebSocketCloseCode code, const std::string_view reason )
{
	m_connection->close( code, reason );
}

} // namespace idhan::http
