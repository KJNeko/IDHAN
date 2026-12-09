#include "events.hpp"

#include <folly/ScopeGuard.h>
#include <folly/coro/Timeout.h>

#include <chrono>
#include <expected>
#include <format>
#include <optional>
#include <simdjson.h>
#include <string>

#include "EventSessions.hpp"
#include "apiAuth.hpp"
#include "idhan/http/json/possiblyMissing.hpp"
#include "idhan/http/reflection/RequestReflection.hpp"
#include "idhan/http/response/ReflectedResponses.hpp"
#include "logging/log.hpp"

namespace idhan::httpapi
{

static constexpr std::chrono::seconds auth_deadline { 10 };

struct MessageEnvelope
{
	std::string type;
	http::possiblyMissing< std::string > uid {};
};

struct AuthRequest
{
	std::string type;
	http::possiblyMissing< std::string > uid {};
	http::possiblyMissing< std::string > api_key;
	http::possiblyMissing< std::string > session_id {};
};

struct AuthReply
{
	std::string type { "auth" };
	http::possiblyMissing< std::string > uid {};
	bool authed;
	http::possiblyMissing< std::string > session_id {};
	http::possiblyMissing< bool > resumed {};
};

struct ErrorReply
{
	std::string type { "error" };
	http::possiblyMissing< std::string > uid {};
	std::string message;
};

template < typename T >
static void sendJson( http::WebSocket& socket, const T& value )
{
	auto json { http::serializeJson( value ) };
	if ( !json )
	{
		log::error( "events: could not serialize a reply: {}", json.error().message );
		socket.close( http::WebSocketCloseCode::internal_error, "Internal server error" );
		return;
	}

	socket.sendText( *json );
}

template < typename T >
static std::expected< T, std::string > decodeMessage( simdjson::dom::parser& parser, const std::string& text )
{
	simdjson::dom::element element {};
	if ( parser.parse( text ).get( element ) != simdjson::SUCCESS ) return std::unexpected( "Message is not JSON" );

	auto decoded { http::decodeJson< T >( element ) };
	if ( !decoded ) return std::unexpected( std::move( decoded.error().message ) );

	return std::move( *decoded );
}

static http::HTTPTask< std::optional< KeyRejection > > verifySocketKey(
	[[maybe_unused]] const http::possiblyMissing< std::string >& key,
	[[maybe_unused]] db::DBContext& db )
{
#ifdef IDHAN_DISABLE_API_AUTH
	co_return std::nullopt;
#else
	if ( !key || key->empty() ) co_return KeyRejection { 400, "api_key is required" };

	co_return co_await verifyApiKey( *key, db );
#endif
}

static http::HTTPTask< std::optional< EventSessionClaim > > authenticate( db::DBContext& db, http::WebSocket& socket )
{
	auto first { co_await folly::coro::co_awaitTry( folly::coro::timeout( socket.receive(), auth_deadline ) ) };
	if ( first.hasException() )
	{
		socket.close( http::WebSocketCloseCode::policy_violation, "Authentication timed out" );
		co_return std::nullopt;
	}

	if ( !first->has_value() ) co_return std::nullopt;

	simdjson::dom::parser parser {};
	auto request { decodeMessage< AuthRequest >( parser, **first ) };
	const bool is_auth { request && request->type == "auth" };
	if ( !is_auth )
	{
		ErrorReply reply { .message = "The first message must be an auth message" };
		if ( request ) reply.uid = request->uid;

		sendJson( socket, reply );
		socket.close( http::WebSocketCloseCode::policy_violation, "Not authenticated" );
		co_return std::nullopt;
	}

	const auto rejection { co_await verifySocketKey( request->api_key, db ) };
	if ( rejection )
	{
		sendJson( socket, AuthReply { .uid = request->uid, .authed = false } );
		socket.close( http::WebSocketCloseCode::policy_violation, rejection->message );
		co_return std::nullopt;
	}

	const auto requested { request->session_id ? Uuid::parse( *request->session_id ) : std::nullopt };
	auto claim { EventSessions::global().claim( socket, requested ) };

	const auto session_id { claim.key.toString() };
	sendJson(
		socket, AuthReply { .uid = request->uid, .authed = true, .session_id = session_id, .resumed = claim.resumed } );
	log::debug(
		"events: socket {} authenticated as session {} ({})",
		socket.id().toString(),
		session_id,
		claim.resumed ? "resumed" : "new" );
	co_return claim;
}

http::HTTPTask<> events( db::DBContext& db, http::WebSocket socket )
{
	const auto session { co_await authenticate( db, socket ) };
	if ( !session ) co_return;

	const auto release {
		folly::makeGuard( [ &session, &socket ] { EventSessions::global().release( session->key, socket ); } )
	};

	simdjson::dom::parser parser {};
	while ( auto message { co_await socket.receive() } )
	{
		auto envelope { decodeMessage< MessageEnvelope >( parser, *message ) };
		if ( !envelope )
		{
			sendJson( socket, ErrorReply { .message = "Messages must be JSON objects with a type" } );
			continue;
		}

		sendJson(
			socket,
			ErrorReply {
				.uid = envelope->uid, .message = std::format( "Unknown message type '{}'", envelope->type ) } );
	}
}

} // namespace idhan::httpapi
