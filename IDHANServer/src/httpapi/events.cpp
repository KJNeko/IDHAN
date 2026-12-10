#include "events.hpp"

#include <folly/ScopeGuard.h>
#include <folly/coro/Timeout.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <simdjson.h>
#include <string>
#include <string_view>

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

struct LogsSubscribedReply
{
	std::string type { "logs_subscribed" };
	http::possiblyMissing< std::string > uid {};
};

struct LogsUnsubscribedReply
{
	std::string type { "logs_unsubscribed" };
	http::possiblyMissing< std::string > uid {};
};

struct AckReply
{
	std::string type;
	http::possiblyMissing< std::string > uid {};
};

struct SubscriptionGroupRequest
{
	std::string type;
	http::possiblyMissing< std::string > uid {};
	SubscriptionGroupID group_id;
};

struct DownloadSessionRequest
{
	std::string type;
	http::possiblyMissing< std::string > uid {};
	DownloadSessionID session_id;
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

	sendJson( socket, LogsSubscribedReply { .uid = uid } );
	EventSessions::global()->subscribeLogs( state, socket, level );
}

static void handleUnsubscribeLogs(
	const http::possiblyMissing< std::string >& uid,
	EventSessionState& state,
	http::WebSocket& socket )
{
	EventSessions::global()->unsubscribeLogs( state );
	sendJson( socket, LogsUnsubscribedReply { .uid = uid } );
}

static void sendStateFailure(
	const std::exception_ptr& failure,
	const http::possiblyMissing< std::string >& uid,
	http::WebSocket& socket )
{
	try
	{
		std::rethrow_exception( failure );
	}
	catch ( const std::exception& error )
	{
		log::error( "events: could not read downloader state: {}", error.what() );
	}

	sendJson( socket, ErrorReply { .uid = uid, .message = "Could not read downloader state" } );
}

static http::HTTPTask<> handleGroupList(
	db::DBContext& db,
	const http::possiblyMissing< std::string >& uid,
	EventSessionState& state,
	http::WebSocket& socket,
	const bool watch )
{
	if ( !watch )
	{
		state.watchGroupList( false );
		sendJson( socket, AckReply { .type = "subscription_groups_unsubscribed", .uid = uid } );
		co_return;
	}

	const auto watched {
		co_await folly::coro::co_awaitTry( DownloaderStateFeed::global().watchGroupList( db, state ) )
	};
	if ( watched.hasException() )
	{
		sendStateFailure( watched.exception().to_exception_ptr(), uid, socket );
		co_return;
	}

	sendJson( socket, AckReply { .type = "subscription_groups_subscribed", .uid = uid } );
}

static http::HTTPTask<> handleGroup(
	db::DBContext& db,
	simdjson::dom::parser& parser,
	const std::string& text,
	const http::possiblyMissing< std::string >& uid,
	EventSessionState& state,
	http::WebSocket& socket,
	const bool watch )
{
	auto request { decodeMessage< SubscriptionGroupRequest >( parser, text ) };
	if ( !request )
	{
		sendJson( socket, ErrorReply { .uid = uid, .message = std::move( request.error() ) } );
		co_return;
	}

	if ( !watch )
	{
		state.watchGroup( request->group_id, false );
		sendJson( socket, AckReply { .type = "subscription_group_unsubscribed", .uid = uid } );
		co_return;
	}

	const auto found {
		co_await folly::coro::co_awaitTry( DownloaderStateFeed::global().watchGroup( db, state, request->group_id ) )
	};
	if ( found.hasException() )
	{
		sendStateFailure( found.exception().to_exception_ptr(), uid, socket );
		co_return;
	}

	if ( !found.value() )
	{
		const auto message { std::format( "Subscription group {} does not exist", request->group_id ) };
		sendJson( socket, ErrorReply { .uid = uid, .message = message } );
		co_return;
	}

	sendJson( socket, AckReply { .type = "subscription_group_subscribed", .uid = uid } );
}

static http::HTTPTask<> handleSessionList(
	db::DBContext& db,
	const http::possiblyMissing< std::string >& uid,
	EventSessionState& state,
	http::WebSocket& socket,
	const bool watch )
{
	if ( !watch )
	{
		state.watchSessionList( false );
		sendJson( socket, AckReply { .type = "download_sessions_unsubscribed", .uid = uid } );
		co_return;
	}

	const auto watched {
		co_await folly::coro::co_awaitTry( DownloaderStateFeed::global().watchSessionList( db, state ) )
	};
	if ( watched.hasException() )
	{
		sendStateFailure( watched.exception().to_exception_ptr(), uid, socket );
		co_return;
	}

	sendJson( socket, AckReply { .type = "download_sessions_subscribed", .uid = uid } );
}

static http::HTTPTask<> handleSession(
	db::DBContext& db,
	simdjson::dom::parser& parser,
	const std::string& text,
	const http::possiblyMissing< std::string >& uid,
	EventSessionState& state,
	http::WebSocket& socket,
	const bool watch )
{
	auto request { decodeMessage< DownloadSessionRequest >( parser, text ) };
	if ( !request )
	{
		sendJson( socket, ErrorReply { .uid = uid, .message = std::move( request.error() ) } );
		co_return;
	}

	if ( !watch )
	{
		state.watchSession( request->session_id, false );
		sendJson( socket, AckReply { .type = "download_session_unsubscribed", .uid = uid } );
		co_return;
	}

	const auto found { co_await folly::coro::co_awaitTry(
		DownloaderStateFeed::global().watchSession( db, state, request->session_id ) ) };
	if ( found.hasException() )
	{
		sendStateFailure( found.exception().to_exception_ptr(), uid, socket );
		co_return;
	}

	if ( !found.value() )
	{
		const auto message { std::format( "Download session {} does not exist", request->session_id ) };
		sendJson( socket, ErrorReply { .uid = uid, .message = message } );
		co_return;
	}

	sendJson( socket, AckReply { .type = "download_session_subscribed", .uid = uid } );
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

		if ( envelope->type == "subscribe_logs" )
		{
			handleSubscribeLogs( parser, *message, envelope->uid, *session->state, socket );
			continue;
		}

		if ( envelope->type == "unsubscribe_logs" )
		{
			handleUnsubscribeLogs( envelope->uid, *session->state, socket );
			continue;
		}

		const std::string_view type { envelope->type };
		auto& state { *session->state };

		if ( type == "subscribe_subscription_groups" || type == "unsubscribe_subscription_groups" )
		{
			co_await handleGroupList( db, envelope->uid, state, socket, type.starts_with( "subscribe" ) );
			continue;
		}

		if ( type == "subscribe_subscription_group" || type == "unsubscribe_subscription_group" )
		{
			co_await handleGroup( db, parser, *message, envelope->uid, state, socket, type.starts_with( "subscribe" ) );
			continue;
		}

		if ( type == "subscribe_download_sessions" || type == "unsubscribe_download_sessions" )
		{
			co_await handleSessionList( db, envelope->uid, state, socket, type.starts_with( "subscribe" ) );
			continue;
		}

		if ( type == "subscribe_download_session" || type == "unsubscribe_download_session" )
		{
			co_await handleSession(
				db, parser, *message, envelope->uid, state, socket, type.starts_with( "subscribe" ) );
			continue;
		}

		sendJson(
			socket,
			ErrorReply {
				.uid = envelope->uid, .message = std::format( "Unknown message type '{}'", envelope->type ) } );
	}
}

} // namespace idhan::httpapi
