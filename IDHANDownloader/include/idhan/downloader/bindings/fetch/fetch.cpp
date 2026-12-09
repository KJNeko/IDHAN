#include "fetch.hpp"

#include <folly/Range.h>
#include <folly/coro/Task.h>

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "BufferedResponse.hpp"
#include "HttpSyntax.hpp"
#include "NetworkContext.hpp"
#include "ReadableStream.hpp"
#include "idhan/downloader/bindings/conversions/BufferSource.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/downloader/bindings/misc/Headers.hpp"
#include "idhan/downloader/bindings/promise/completePromise.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"
#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"
#include "idhan/downloader/bindings/reflect/readOption.hpp"
#include "idhan/downloader/bindings/url/URLSearchParams.hpp"
#include "idhan/downloader/handles/JSArray.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::js::fetch
{

struct ResponseJson
{
	std::string text;
};

static JSValue convertFromNative( JSContext* ctx, ResponseJson&& body )
{
	return JS_ParseJSON( ctx, body.text.data(), body.text.size(), "<response body>" );
}

static folly::coro::Task< ResponseJson > readJson( std::shared_ptr< ByteStreamSource > source )
{
	co_return ResponseJson { co_await readResponseText( std::move( source ) ) };
}

static folly::coro::Task< std::shared_ptr< Blob > > readBlob(
	std::shared_ptr< network::ResponseBody > body,
	std::string type )
{
	co_return co_await body->takeBlob( std::move( type ) );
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

	JSValueHandle consume( const JSObject& receiver, std::invocable< std::shared_ptr< ByteStreamSource > > auto read )
	{
		auto source { m_body->consume() };
		if ( !source ) return rejectPromise( receiver, "Response body is already used or locked" );

		const auto& context { receiver.context() };
		auto task { read( std::move( source ) ) };
		return startPromise( context, std::move( task ) );
	}

  public:

	[[= Method( "text" )]] JSValueHandle text( const JSObject& receiver )
	{
		return consume( receiver, readResponseText );
	}

	[[= Method( "arrayBuffer" )]] JSValueHandle arrayBuffer( const JSObject& receiver )
	{
		return consume( receiver, readArrayBuffer );
	}

	[[= Method( "json" )]] JSValueHandle json( const JSObject& receiver ) { return consume( receiver, readJson ); }

	[[= Method( "blob" )]] JSValueHandle blob( const JSObject& receiver )
	{
		auto type { m_headers->get( "content-type" ).value_or( "" ) };
		folly::toLowerAscii( type );
		const auto read = [ &type ]( std::shared_ptr< ByteStreamSource > source )
		{
			return readBlob(
				std::static_pointer_cast< network::ResponseBody >( std::move( source ) ), std::move( type ) );
		};
		return consume( receiver, read );
	}
};

using NetworkRequest = network::NetworkContext::Request;

static constexpr std::string_view text_content_type { "text/plain;charset=UTF-8" };
static constexpr std::string_view form_content_type { "application/x-www-form-urlencoded;charset=UTF-8" };

struct BodyContent
{
	std::vector< std::byte > bytes;
	std::optional< std::string_view > content_type {};
};

static std::expected< std::string, JSException > requestMethod( const JSValueHandle& value )
{
	if ( value.isUndefined() ) return std::string { "GET" };

	auto method_e { value.toString() };
	if ( !method_e.has_value() ) return std::unexpected { std::move( method_e.error() ) };

	auto& method { *method_e };
	if ( !network::isHeaderToken( method ) )
		return std::unexpected { JSException::typeError( value.context(), "Invalid HTTP method" ) };

	for ( const std::string_view forbidden : { "CONNECT", "TRACE", "TRACK" } )
	{
		if ( network::equalsIgnoreCase( method, forbidden ) )
			return std::unexpected { JSException::typeError( value.context(), "Forbidden HTTP method" ) };
	}

	for ( const std::string_view normalized : { "DELETE", "GET", "HEAD", "OPTIONS", "POST", "PUT" } )
	{
		if ( network::equalsIgnoreCase( method, normalized ) ) return std::string { normalized };
	}

	return std::move( method );
}

static std::expected< void, JSException > appendHeader(
	NetworkRequest& request,
	const std::shared_ptr< JSContext >& context,
	std::string name,
	std::string_view value )
{
	if ( !network::isHeaderToken( name ) )
		return std::unexpected { JSException::typeError( context, "Invalid HTTP header name" ) };

	value = network::trimHttpWhitespace( value );
	if ( value.find_first_of( std::string_view { "\0\r\n", 3 } ) != std::string_view::npos )
		return std::unexpected { JSException::typeError( context, "Invalid HTTP header value" ) };

	request.headers.emplace_back( std::move( name ), std::string { value } );
	return {};
}

static std::expected< void, JSException > appendHeaderValues(
	NetworkRequest& request,
	const JSValueHandle& name,
	const JSValueHandle& value )
{
	auto name_e { name.toString() };
	if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

	auto value_e { value.toString() };
	if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

	return appendHeader( request, name.context(), std::move( *name_e ), *value_e );
}

static std::expected< void, JSException > appendHeaderPairs( NetworkRequest& request, const JSArray& pairs )
{
	auto count_e { pairs.length() };
	if ( !count_e.has_value() ) return std::unexpected { std::move( count_e.error() ) };

	for ( std::uint32_t index {}; index < *count_e; ++index )
	{
		auto pair_e { pairs.getElement( index ).and_then( JSArray::fromValue ) };
		if ( !pair_e.has_value() ) return std::unexpected { std::move( pair_e.error() ) };

		auto& pair { *pair_e };
		auto size_e { pair.length() };
		if ( !size_e.has_value() ) return std::unexpected { std::move( size_e.error() ) };

		if ( *size_e != 2 )
			return std::unexpected {
				JSException::typeError( pairs.context(), "Each header pair must contain a name and a value" )
			};

		auto name_e { pair.getElement( 0 ) };
		if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

		auto value_e { pair.getElement( 1 ) };
		if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

		auto appended_e { appendHeaderValues( request, *name_e, *value_e ) };
		if ( !appended_e.has_value() ) return std::unexpected { std::move( appended_e.error() ) };
	}

	return {};
}

static std::expected< void, JSException > appendHeaderRecord( NetworkRequest& request, const JSObject& record )
{
	return record.forEachOwnEnumerable(
		[ &request, &record ]( const JSValueHandle& key, const JSAtom atom ) -> std::expected< void, JSException >
		{
			if ( !key.isString() ) return {};

			return record.getProperty( atom ).and_then( [ &request, &key ]( const JSValueHandle& value )
			                                            { return appendHeaderValues( request, key, value ); } );
		} );
}

std::expected< void, JSException > appendHeaders( NetworkRequest& request, const JSValueHandle& headers )
{
	if ( headers.isNullish() ) return {};

	const auto* native { bindingHandle< Headers >( headers.get() ) };
	if ( native )
	{
		for ( const auto& [ name, value ] : native->m_instance->entries() )
		{
			auto appended_e { appendHeader( request, headers.context(), name, value ) };
			if ( !appended_e.has_value() ) return std::unexpected { std::move( appended_e.error() ) };
		}

		return {};
	}

	auto array_e { headers.isArray() };
	if ( !array_e.has_value() ) return std::unexpected { std::move( array_e.error() ) };

	if ( *array_e )
		return JSArray::fromValue( headers.duplicate() )
		    .and_then( [ &request ]( const JSArray& pairs ) { return appendHeaderPairs( request, pairs ); } );

	return JSObject::fromValue( headers.duplicate() )
	    .and_then( [ &request ]( const JSObject& record ) { return appendHeaderRecord( request, record ); } );
}

static std::expected< BodyContent, JSException > textBody(
	const JSValueHandle& body,
	const std::string_view content_type )
{
	return body.toString().transform(
		[ content_type ]( const std::string& text )
		{
			const auto bytes { std::as_bytes( std::span { text } ) };
			return BodyContent { .bytes = { bytes.begin(), bytes.end() }, .content_type = content_type };
		} );
}

static std::expected< BodyContent, JSException > bodyContent( const JSValueHandle& body )
{
	const auto& context { body.context() };
	if ( body.isString() ) return textBody( body, text_content_type );

	if ( bindingHandle< URLSearchParams >( body.get() ) ) return textBody( body, form_content_type );

	if ( bindingHandle< ReadableStream >( body.get() ) )
		return std::unexpected { JSException::typeError( context, "Streaming request bodies are not supported" ) };

	if ( bindingHandle< Blob >( body.get() ) )
		return std::unexpected { JSException::typeError( context, "Blob request bodies are not supported" ) };

	auto bytes_e { bufferSourceBytes( body ) };
	if ( !bytes_e.has_value() ) return std::unexpected { std::move( bytes_e.error() ) };

	auto& bytes { *bytes_e };
	if ( bytes ) return BodyContent { .bytes = std::move( *bytes ) };

	return textBody( body, text_content_type );
}

static std::expected< void, JSException > setBody( NetworkRequest& request, const JSValueHandle& body )
{
	if ( body.isNullish() ) return {};

	if ( request.method == "GET" )
		return std::unexpected { JSException::typeError( body.context(), "GET requests cannot have a body" ) };

	if ( request.method == "HEAD" )
		return std::unexpected { JSException::typeError( body.context(), "HEAD requests cannot have a body" ) };

	auto content_e { bodyContent( body ) };
	if ( !content_e.has_value() ) return std::unexpected { std::move( content_e.error() ) };

	auto& content { *content_e };
	request.body = std::move( content.bytes );
	if ( !content.content_type ) return {};

	if ( request.hasHeader( "Content-Type" ) ) return {};

	request.headers.emplace_back( "Content-Type", std::string { *content.content_type } );
	return {};
}

std::expected< network::NetworkContext::Request, JSException > fetchRequest(
	const JSValueHandle& input,
	const std::optional< JSValueHandle >& init_value )
{
	auto url_e { input.toString() };
	if ( !url_e.has_value() ) return std::unexpected { std::move( url_e.error() ) };

	NetworkRequest request { .url = std::move( *url_e ) };
	if ( !init_value ) return request;

	if ( init_value->isNull() ) return request;

	auto init_e { JSObject::fromValue( init_value->duplicate() ) };
	if ( !init_e.has_value() ) return std::unexpected { std::move( init_e.error() ) };

	auto& init { *init_e };
	auto method_e { readOption( init, "method", requestMethod ) };
	if ( !method_e.has_value() ) return std::unexpected { std::move( method_e.error() ) };

	request.method = std::move( *method_e );
	auto appended_e { readOption( init, "headers", appendHeaders, request ) };
	if ( !appended_e.has_value() ) return std::unexpected { std::move( appended_e.error() ) };

	auto body_set_e { readOption( init, "body", setBody, request ) };
	if ( !body_set_e.has_value() ) return std::unexpected { std::move( body_set_e.error() ) };

	return request;
}

static folly::coro::Task< std::shared_ptr< Response > > sendRequest(
	std::shared_ptr< network::NetworkContext > fetch_ctx,
	NetworkRequest request )
{
	auto response_e { co_await fetch_ctx->request( std::move( request ) ) };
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

JSValueHandle startFetch( const std::shared_ptr< JSContext >& context, network::NetworkContext::Request request )
{
	const auto runtime { IDHANJSRuntime::fromContext( context.get() ) };
	request.progress = runtime->progress;
	auto task { sendRequest( runtime->networkContext(), std::move( request ) ) };
	return startPromise( context, std::move( task ) );
}

[[= globalMethod( "fetch" )]] static JSValueHandle fetchPage( JSValueHandle input, std::optional< JSValueHandle > init )
{
	const auto& context { input.context() };
	auto request_e { fetchRequest( input, init ) };
	if ( !request_e.has_value() ) return completePromise( context, std::unexpected { std::move( request_e.error() ) } );

	return startFetch( context, std::move( *request_e ) );
}

std::expected< void, JSException > installBindings( std::shared_ptr< IDHANJSRuntime > ctx )
{
	auto stream_e { ReadableStream::install( ctx ) };
	if ( !stream_e.has_value() ) return std::unexpected { std::move( stream_e.error() ) };

	auto response_e { installClassBindings< Response >( ctx ) };
	if ( !response_e.has_value() ) return std::unexpected { std::move( response_e.error() ) };

	return installGlobalMethods< ^^idhan::js::fetch >( ctx );
}

} // namespace idhan::js::fetch
