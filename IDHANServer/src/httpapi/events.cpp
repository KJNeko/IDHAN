#include "events.hpp"

#include <folly/ScopeGuard.h>
#include <folly/coro/Timeout.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <set>
#include <simdjson.h>
#include <string>
#include <string_view>
#include <vector>

#include "EventSessions.hpp"
#include "apiAuth.hpp"
#include "DownloaderStateFeed.hpp"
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
	http::possiblyMissing< std::uint64_t > seq {};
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

struct SubscribeLogsRequest
{
	std::string type;
	http::possiblyMissing< std::string > uid {};
	http::possiblyMissing< std::string > level {};
};

struct AckReply
{
	std::string type;
	http::possiblyMissing< std::string > uid {};
};

struct EventSubscriptionRequest
{
	std::string type;
	http::possiblyMissing< std::string > uid {};
	std::vector< std::string > events;
	http::possiblyMissing< DownloadSessionID > session_id {};
	http::possiblyMissing< SubscriptionGroupID > group_id {};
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
	auto claim { EventSessions::global()->claim( socket, requested ) };

	const auto session_id { claim.key.toString() };
	sendJson(
		socket, AuthReply { .uid = request->uid, .authed = true, .session_id = session_id, .resumed = claim.resumed } );
	log::debug(
		"events: socket {} authenticated as session {} ({})",
		socket.id().toString(),
		session_id,
		claim.resumed ? "resumed" : "new" );

	std::optional< std::uint64_t > client_seq {};
	if ( claim.resumed ) client_seq = request->seq;

	claim.state->resume( client_seq );
	co_return claim;
}

static void handleSubscribeLogs(
	simdjson::dom::parser& parser,
	const std::string& text,
	const http::possiblyMissing< std::string >& uid,
	EventSessionState& state,
	http::WebSocket& socket )
{
	auto request { decodeMessage< SubscribeLogsRequest >( parser, text ) };
	if ( !request )
	{
		sendJson( socket, ErrorReply { .uid = uid, .message = std::move( request.error() ) } );
		return;
	}

	const auto level_name { request->level.value_or( "info" ) };
	const auto level { spdlog::level::from_str( level_name ) };
	if ( level == spdlog::level::off )
	{
		sendJson( socket, ErrorReply { .uid = uid, .message = std::format( "Unknown log level '{}'", level_name ) } );
		return;
	}

	sendJson( socket, AckReply { .type = "logs_subscribed", .uid = uid } );
	EventSessions::global()->subscribeLogs( state, socket, level );
}

static void handleUnsubscribeLogs(
	const http::possiblyMissing< std::string >& uid,
	EventSessionState& state,
	http::WebSocket& socket )
{
	EventSessions::global()->unsubscribeLogs( state );
	sendJson( socket, AckReply { .type = "logs_unsubscribed", .uid = uid } );
}

static std::expected< std::set< EventTarget >, std::string > resolveTargets( const EventSubscriptionRequest& request )
{
	if ( request.events.empty() ) return std::unexpected( "Name at least one event" );

	std::set< EventTarget > targets {};
	for ( const auto& name : request.events )
	{
		const auto kind { findEventKind( name ) };
		if ( !kind ) return std::unexpected( std::format( "Unknown event '{}'", name ) );

		std::optional< Integer > id {};
		switch ( eventKindInfo( *kind ).scope )
		{
			case EventScope::session:
				id = request.session_id;
				break;
			case EventScope::group:
				id = request.group_id;
				break;
			case EventScope::global:
				break;
		}

		targets.insert( EventTarget { .kind = *kind, .id = id } );
	}

	return targets;
}

static http::HTTPTask<> handleEventSubscription(
	db::DBContext& db,
	simdjson::dom::parser& parser,
	const std::string& text,
	const http::possiblyMissing< std::string >& uid,
	EventSessionState& state,
	http::WebSocket& socket,
	const bool subscribe )
{
	auto request { decodeMessage< EventSubscriptionRequest >( parser, text ) };
	if ( !request )
	{
		sendJson( socket, ErrorReply { .uid = uid, .message = std::move( request.error() ) } );
		co_return;
	}

	auto targets { resolveTargets( *request ) };
	if ( !targets )
	{
		sendJson( socket, ErrorReply { .uid = uid, .message = std::move( targets.error() ) } );
		co_return;
	}

	if ( !subscribe )
	{
		state.unsubscribe( *targets );
		sendJson( socket, AckReply { .type = "unsubscribed", .uid = uid } );
		co_return;
	}

	const auto result {
		co_await folly::coro::co_awaitTry( DownloaderStateFeed::global().subscribe( db, state, std::move( *targets ) ) )
	};
	if ( result.hasException() )
	{
		log::error( "events: could not read downloader state: {}", result.exception().what().c_str() );
		sendJson( socket, ErrorReply { .uid = uid, .message = "Could not read downloader state" } );
		co_return;
	}

	if ( result.value() )
	{
		sendJson( socket, ErrorReply { .uid = uid, .message = *result.value() } );
		co_return;
	}

	sendJson( socket, AckReply { .type = "subscribed", .uid = uid } );
}

http::HTTPTask<> events( db::DBContext& db, http::WebSocket socket )
{
	const auto session { co_await authenticate( db, socket ) };
	if ( !session ) co_return;

	const auto release {
		folly::makeGuard( [ &session, &socket ] { EventSessions::global()->release( session->key, socket ); } )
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

		const std::string_view type { envelope->type };
		auto& state { *session->state };

		if ( type == "subscribe_logs" )
		{
			handleSubscribeLogs( parser, *message, envelope->uid, state, socket );
			continue;
		}

		if ( type == "unsubscribe_logs" )
		{
			handleUnsubscribeLogs( envelope->uid, state, socket );
			continue;
		}

		if ( type == "subscribe" || type == "unsubscribe" )
		{
			co_await handleEventSubscription( db, parser, *message, envelope->uid, state, socket, type == "subscribe" );
			continue;
		}

		sendJson(
			socket,
			ErrorReply {
				.uid = envelope->uid, .message = std::format( "Unknown message type '{}'", envelope->type ) } );
	}
}

} // namespace idhan::httpapi
