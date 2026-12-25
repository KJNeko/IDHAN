#include "fetch.hpp"

#include <folly/String.h>
#include <folly/coro/Task.h>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "BufferedResponse.hpp"
#include "NetworkContext.hpp"
#include "ReadableStream.hpp"
#include "Request.hpp"
#include "consumeBody.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/downloader/bindings/misc/Headers.hpp"
#include "idhan/downloader/bindings/promise/completePromise.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"
#include "idhan/downloader/session/ParserSite.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::js::fetch
{

static folly::coro::Task< std::shared_ptr< Blob > > readBlob(
	std::shared_ptr< network::ResponseBody > body,
	std::string type )
{
	co_return co_await body->takeBlob( std::move( type ) );
}

struct Response
{
	[[= Getter( "type" )]] std::string m_type { "basic" };
	[[= Getter( "status" )]] std::uint16_t m_status {};
	[[= Getter( "statusText" )]] std::string m_status_text {};
	[[= Getter( "url" )]] std::string m_url {};
	[[= Getter( "headers" )]] std::shared_ptr< Headers > m_headers {};
	[[= Getter( "body" )]] std::shared_ptr< ReadableStream > m_body {};

	[[= Getter( "bodyUsed" )]] bool bodyUsed() const noexcept { return m_body && m_body->used(); }

	[[= Getter( "ok" )]] bool ok() const noexcept { return m_status >= 200 && m_status < 300; }

	[[= Method( "text" )]] JSValueHandle text( const JSObject& receiver )
	{
		return consumeBody( receiver, m_body, readResponseText );
	}

	[[= Method( "arrayBuffer" )]] JSValueHandle arrayBuffer( const JSObject& receiver )
	{
		return consumeBody( receiver, m_body, readArrayBuffer );
	}

	[[= Method( "json" )]] JSValueHandle json( const JSObject& receiver )
	{
		return consumeBody( receiver, m_body, readJson );
	}

	[[= Method( "bytes" )]] JSValueHandle bytes( const JSObject& receiver )
	{
		return consumeBody( receiver, m_body, readUint8Array );
	}

	[[= Method( "blob" )]] JSValueHandle blob( const JSObject& receiver )
	{
		auto type { m_headers->combined( "content-type" ).value_or( "" ) };
		folly::toLowerAscii( type );
		const auto read = [ &type ]( std::shared_ptr< ByteStreamSource > source )
		{
			return readBlob(
				std::static_pointer_cast< network::ResponseBody >( std::move( source ) ), std::move( type ) );
		};
		return consumeBody( receiver, m_body, read );
	}
};

using NetworkRequest = network::NetworkContext::Request;

std::expected< void, JSException > appendHeaders( NetworkRequest& request, const JSValueHandle& headers )
{
	if ( headers.isNullish() ) return {};

	Headers parsed {};
	auto filled_e { parsed.fill( headers ) };
	if ( !filled_e.has_value() ) return std::unexpected { std::move( filled_e.error() ) };

	request.headers.append_range( parsed.requestFields() );
	return {};
}

static std::shared_ptr< Response > opaqueRedirect( const network::NetworkContext::Response& response )
{
	response.body->cancel();
	auto result { std::make_shared< Response >() };
	result->m_type = "opaqueredirect";
	result->m_url = response.url;
	result->m_headers = std::make_shared< Headers >();
	return result;
}

static folly::coro::Task< std::shared_ptr< Response > > sendRequest(
	std::shared_ptr< network::NetworkContext > fetch_ctx,
	NetworkRequest request,
	const downloader::RedirectMode redirect )
{
	auto response {
		co_await downloader::sendFollowingRedirects( std::move( fetch_ctx ), std::move( request ), redirect )
	};
	const bool unfollowed {
		redirect == downloader::RedirectMode::manual && downloader::isRedirectStatus( response.status )
	};
	if ( unfollowed ) co_return opaqueRedirect( response );

	auto result { std::make_shared< Response >() };
	result->m_body = std::make_shared< ReadableStream >( std::move( response.body ) );
	result->m_status = static_cast< std::uint16_t >( response.status );
	result->m_status_text = std::move( response.status_text );
	result->m_url = std::move( response.url );
	result->m_headers = std::make_shared< Headers >();
	for ( auto& [ name, value ] : response.headers ) result->m_headers->appendField( name, std::move( value ) );

	co_return result;
}

[[= globalMethod( "fetch" )]] static JSValueHandle fetchPage( JSValueHandle input, std::optional< JSValueHandle > init )
{
	const auto& context { input.context() };
	auto request_e { Request::create( input, init ) };
	if ( !request_e.has_value() ) return completePromise( context, std::unexpected { std::move( request_e.error() ) } );

	auto network_e { ( *request_e )->send( context ) };
	if ( !network_e.has_value() ) return completePromise( context, std::unexpected { std::move( network_e.error() ) } );

	const auto runtime { IDHANJSRuntime::fromContext( context.get() ) };
	auto& network { *network_e };
	if ( runtime->site ) runtime->site->authorize( network );

	network.progress = runtime->progress;
	auto task { sendRequest( runtime->networkContext(), std::move( network ), ( *request_e )->m_redirect ) };
	return startPromise( context, std::move( task ) );
}

std::expected< void, JSException > installBindings( std::shared_ptr< IDHANJSRuntime > ctx )
{
	auto stream_e { ReadableStream::install( ctx ) };
	if ( !stream_e.has_value() ) return std::unexpected { std::move( stream_e.error() ) };

	auto response_e {
		installClassBindings< Response >( ctx ).and_then( [ &ctx ] { return tagPrototype< Response >( ctx ); } )
	};
	if ( !response_e.has_value() ) return std::unexpected { std::move( response_e.error() ) };

	auto request_e { Request::install( ctx ) };
	if ( !request_e.has_value() ) return std::unexpected { std::move( request_e.error() ) };

	return installGlobalMethods< ^^idhan::js::fetch >( ctx );
}

} // namespace idhan::js::fetch
