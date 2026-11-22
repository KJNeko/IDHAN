#include "fetch.hpp"

#include <folly/coro/Task.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "NetworkContext.hpp"
#include "ReadableStream.hpp"
#include "StreamPromise.hpp"
#include "idhan/downloader/bindings/misc/Headers.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"

namespace idhan::js::fetch
{

struct ResponseBuffer
{
	std::vector< std::byte > bytes;
};

struct ResponseJson
{
	std::string text;
};

static JSValue convertFromNative( JSContext* ctx, ResponseBuffer&& body )
{
	const auto* bytes { reinterpret_cast< const std::uint8_t* >( body.bytes.data() ) };
	return JS_NewArrayBufferCopy( ctx, bytes, body.bytes.size() );
}

static JSValue convertFromNative( JSContext* ctx, ResponseJson&& body )
{
	return JS_ParseJSON( ctx, body.text.data(), body.text.size(), "<response body>" );
}

static folly::coro::Task< std::string > readText( std::shared_ptr< network::ResponseBody > source )
{
	std::string text {};
	for ( auto chunk = co_await source->read(); !chunk.empty(); chunk = co_await source->read() )
		text.append( reinterpret_cast< const char* >( chunk.data() ), chunk.size() );

	co_return text;
}

static folly::coro::Task< ResponseBuffer > readBuffer( std::shared_ptr< network::ResponseBody > source )
{
	auto bytes { co_await source->read() };
	for ( auto chunk = co_await source->read(); !chunk.empty(); chunk = co_await source->read() )
		bytes.insert( bytes.end(), chunk.begin(), chunk.end() );

	co_return ResponseBuffer { std::move( bytes ) };
}

static folly::coro::Task< ResponseJson > readJson( std::shared_ptr< network::ResponseBody > source )
{
	co_return ResponseJson { co_await readText( std::move( source ) ) };
}

struct Response
{
	[[= Getter( "status" )]] std::uint16_t m_status {};
	[[= Getter( "statusText" )]] std::string m_status_text {};
	[[= Getter( "url" )]] std::string m_url {};
	[[= Getter( "headers" )]] std::shared_ptr< Headers > m_headers {};
	[[= Getter( "body" )]] std::shared_ptr< ReadableStream > m_body {};

	[[= Getter( "bodyUsed" )]] bool bodyUsed() const noexcept { return m_body->used(); }

	[[= Getter( "ok" )]] bool ok() const noexcept { return m_status >= 200 && m_status < 300; }

  private:

	template < typename T >
	JSValueHandle consume(
		const JSObject& receiver,
		folly::coro::Task< T > ( *read )( std::shared_ptr< network::ResponseBody > ) )
	{
		auto source { m_body->consume() };
		if ( !source ) return rejectStreamPromise( receiver, "Response body is already used or locked" );

		const auto& context { receiver.context() };
		return JSValueHandle { context, startPromise( context.get(), read( std::move( source ) ), {} ) };
	}

  public:

	[[= Method( "text" )]] JSValueHandle text( const JSObject& receiver ) { return consume( receiver, readText ); }

	[[= Method( "arrayBuffer" )]] JSValueHandle arrayBuffer( const JSObject& receiver )
	{
		return consume( receiver, readBuffer );
	}

	[[= Method( "json" )]] JSValueHandle json( const JSObject& receiver ) { return consume( receiver, readJson ); }
};

[[= globalMethod( "fetch" )]] static folly::coro::Task< std::shared_ptr< Response > > fetchPage( std::string url )
{
	auto fetch_ctx { network::ctx() };
	auto response_e { co_await fetch_ctx->get( std::move( url ) ) };
	if ( !response_e.has_value() ) throw std::runtime_error { std::move( response_e.error() ) };

	auto& response { response_e.value() };
	auto result { std::make_shared< Response >() };
	result->m_body = std::make_shared< ReadableStream >( std::move( response.body ) );
	result->m_status = static_cast< std::uint16_t >( response.status );
	result->m_status_text = std::move( response.status_text );
	result->m_url = std::move( response.url );
	result->m_headers = std::make_shared< Headers >();
	for ( auto& [ name, value ] : response.headers ) result->m_headers->set( name, std::move( value ) );

	co_return result;
}

std::expected< void, JSException > installBindings( std::shared_ptr< IDHANJSRuntime > ctx )
{
	auto stream_e { ReadableStream::install( ctx ) };
	if ( !stream_e.has_value() ) return stream_e;

	auto response_e { installClassBindings< Response >( ctx, illegalStreamConstructor, 0 ) };
	if ( !response_e.has_value() ) return response_e;

	return installGlobalMethods< ^^idhan::js::fetch >( ctx );
}

} // namespace idhan::js::fetch
