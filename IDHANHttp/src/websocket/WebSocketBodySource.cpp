#include "idhan/http/websocket/WebSocketBodySource.hpp"

#include <folly/ScopeGuard.h>

#include <utility>

namespace idhan::http
{

WebSocketBodySource::WebSocketBodySource( std::shared_ptr< WebSocketConnection > connection ) :
  m_connection( std::move( connection ) )
{
	setHeapAllocated();
}

folly::coro::Task< proxygen::coro::HTTPHeaderEvent > WebSocketBodySource::readHeaderEvent()
{
	auto message { std::make_unique< proxygen::HTTPMessage >() };
	message->setStatusCode( 101 );
	message->setStatusMessage( proxygen::HTTPMessage::getDefaultReason( 101 ) );
	message->setEgressWebsocketUpgrade();
	co_return proxygen::coro::HTTPHeaderEvent { std::move( message ), false };
}

folly::coro::Task< proxygen::coro::HTTPBodyEvent > WebSocketBodySource::readBodyEvent(
	[[maybe_unused]] const std::uint32_t max )
{
	auto frame { co_await m_connection->nextOutbound() };
	proxygen::coro::HTTPBodyEvent event { std::move( frame.bytes ), frame.last };
	auto guard { folly::makeGuard( lifetime( event ) ) };
	co_return event;
}

void WebSocketBodySource::stopReading( folly::Optional< const proxygen::coro::HTTPErrorCode > ) noexcept
{
	m_connection->abandon();
	if ( heapAllocated_ ) delete this;
}

} // namespace idhan::http
