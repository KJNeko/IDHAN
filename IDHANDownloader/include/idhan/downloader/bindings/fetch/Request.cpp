#include "Request.hpp"

#include <folly/io/IOBuf.h>

#include <ada.h>
#include <array>
#include <cstddef>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "BufferedResponse.hpp"
#include "HttpSyntax.hpp"
#include "consumeBody.hpp"
#include "idhan/downloader/bindings/conversions/BufferSource.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"
#include "idhan/downloader/bindings/url/URLSearchParams.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::js::fetch
{

using downloader::RedirectMode;

static constexpr std::string_view text_content_type { "text/plain;charset=UTF-8" };
static constexpr std::string_view form_content_type { "application/x-www-form-urlencoded;charset=UTF-8" };

struct BodyContent
{
	std::vector< std::byte > bytes;
	std::optional< std::string_view > content_type {};
};

static constexpr std::array< std::pair< std::string_view, RedirectMode >, 3 > redirect_modes { {
	{ "follow", RedirectMode::follow },
	{ "error", RedirectMode::error },
	{ "manual", RedirectMode::manual },
} };

static std::expected< std::string, JSException > requestMethod( const JSValueHandle& value )
{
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

struct RequestInit
{
	std::optional< BodyContent > body {};
	std::shared_ptr< Headers > headers {};
	std::optional< std::string > method {};
	std::optional< RedirectMode > redirect {};
};

static std::expected< RedirectMode, JSException > redirectMode( const JSValueHandle& value )
{
	auto text_e { value.toString() };
	if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

	for ( const auto& [ name, mode ] : redirect_modes )
	{
		if ( *text_e == name ) return mode;
	}

	return std::unexpected {
		JSException::typeError( value.context(), "Expected redirect to be follow, error or manual" )
	};
}

// Web IDL reads dictionary members in alphabetical order.
static std::expected< RequestInit, JSException > readInit( const std::optional< JSValueHandle >& value )
{
	RequestInit init {};
	if ( !value || value->isNullish() ) return init;

	auto options_e { JSObject::fromValue( value->duplicate() ) };
	if ( !options_e.has_value() ) return std::unexpected { std::move( options_e.error() ) };

	const auto& options { *options_e };
	auto body_e { options.getProperty( "body" ) };
	if ( !body_e.has_value() ) return std::unexpected { std::move( body_e.error() ) };

	if ( !body_e->isNullish() )
	{
		auto content_e { bodyContent( *body_e ) };
		if ( !content_e.has_value() ) return std::unexpected { std::move( content_e.error() ) };

		init.body = std::move( *content_e );
	}

	auto headers_e { options.getProperty( "headers" ) };
	if ( !headers_e.has_value() ) return std::unexpected { std::move( headers_e.error() ) };

	if ( !headers_e->isUndefined() )
	{
		init.headers = std::make_shared< Headers >();
		auto filled_e { init.headers->fill( *headers_e ) };
		if ( !filled_e.has_value() ) return std::unexpected { std::move( filled_e.error() ) };
	}

	auto method_e { options.getProperty( "method" ) };
	if ( !method_e.has_value() ) return std::unexpected { std::move( method_e.error() ) };

	if ( !method_e->isUndefined() )
	{
		auto normalized_e { requestMethod( *method_e ) };
		if ( !normalized_e.has_value() ) return std::unexpected { std::move( normalized_e.error() ) };

		init.method = std::move( *normalized_e );
	}

	auto redirect_e { options.getProperty( "redirect" ) };
	if ( !redirect_e.has_value() ) return std::unexpected { std::move( redirect_e.error() ) };

	if ( !redirect_e->isUndefined() )
	{
		auto mode_e { redirectMode( *redirect_e ) };
		if ( !mode_e.has_value() ) return std::unexpected { std::move( mode_e.error() ) };

		init.redirect = *mode_e;
	}

	auto signal_e { options.getProperty( "signal" ) };
	if ( !signal_e.has_value() ) return std::unexpected { std::move( signal_e.error() ) };

	if ( !signal_e->isNullish() )
		return std::unexpected { JSException::typeError( options.context(), "Request signals are not supported" ) };

	return init;
}

static std::expected< std::string, JSException > requestUrl(
	const std::shared_ptr< JSContext >& context,
	const std::string_view text )
{
	const auto url { ada::parse< ada::url_aggregator >( text ) };
	if ( !url ) return std::unexpected { JSException::typeError( context, "Invalid request URL" ) };

	if ( url->has_credentials() )
		return std::unexpected { JSException::typeError( context, "Request URLs cannot contain credentials" ) };

	return std::string { url->get_href() };
}

static bool isUnusable( const Request& request )
{
	return request.m_body && ( request.m_body->used() || request.m_body->locked() );
}

static JSException unusableBody( const std::shared_ptr< JSContext >& context )
{
	return JSException::typeError( context, "Request body is already used or locked" );
}

std::expected< std::shared_ptr< Request >, JSException > Request::create(
	const JSValueHandle& input,
	const std::optional< JSValueHandle >& init_value )
{
	const auto& context { input.context() };
	const auto* handle { bindingHandle< Request >( input.get() ) };
	const auto original { handle ? handle->m_instance : std::shared_ptr< Request > {} };
	std::string text {};
	if ( !original )
	{
		auto text_e { input.toString() };
		if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

		text = std::move( *text_e );
	}

	auto init_e { readInit( init_value ) };
	if ( !init_e.has_value() ) return std::unexpected { std::move( init_e.error() ) };

	auto& init { *init_e };
	auto request { std::make_shared< Request >() };
	if ( original )
	{
		request->m_url = original->m_url;
		request->m_method = original->m_method;
		request->m_redirect = original->m_redirect;
		request->m_headers = std::make_shared< Headers >( *original->m_headers );
	}
	else
	{
		auto url_e { requestUrl( context, text ) };
		if ( !url_e.has_value() ) return std::unexpected { std::move( url_e.error() ) };

		request->m_url = std::move( *url_e );
	}

	if ( init.method ) request->m_method = std::move( *init.method );

	if ( init.redirect ) request->m_redirect = *init.redirect;

	if ( init.headers ) request->m_headers = std::move( init.headers );

	const bool inherits_body { !init.body && original && original->m_content };
	const bool bodyless_method { request->m_method == "GET" || request->m_method == "HEAD" };
	if ( bodyless_method && ( init.body || inherits_body ) )
		return std::unexpected { JSException::typeError( context, "GET and HEAD requests cannot have a body" ) };

	if ( inherits_body )
	{
		if ( isUnusable( *original ) ) return std::unexpected { unusableBody( context ) };

		request->m_content = original->m_content;
		original->m_body->consume();
	}

	if ( init.body )
	{
		const auto& [ bytes, content_type ] { *init.body };
		request->m_content =
			std::make_shared< Blob >( folly::IOBuf::copyBuffer( bytes.data(), bytes.size() ), std::string {} );
		if ( content_type && !request->m_headers->combined( "Content-Type" ) )
			request->m_headers->appendField( "Content-Type", std::string { *content_type } );
	}

	if ( request->m_content ) request->m_body = request->m_content->stream();

	return request;
}

std::expected< network::NetworkContext::Request, JSException > Request::send(
	const std::shared_ptr< JSContext >& context )
{
	network::NetworkContext::Request request {
		.url = m_url, .method = m_method, .headers = m_headers->requestFields()
	};
	if ( !m_content ) return request;

	if ( isUnusable( *this ) ) return std::unexpected { unusableBody( context ) };

	const auto chunks { m_content->memoryChunks() };
	const auto bytes { std::as_bytes( std::span { chunks->coalesce() } ) };
	request.body.assign( bytes.begin(), bytes.end() );
	m_body->consume();
	return request;
}

std::string Request::redirect() const
{
	for ( const auto& [ name, mode ] : redirect_modes )
	{
		if ( mode == m_redirect ) return std::string { name };
	}

	std::unreachable();
}

std::expected< std::shared_ptr< Request >, JSException > Request::clone( const JSObject& receiver ) const
{
	if ( isUnusable( *this ) ) return std::unexpected { unusableBody( receiver.context() ) };

	auto copy { std::make_shared< Request >( *this ) };
	copy->m_headers = std::make_shared< Headers >( *m_headers );
	if ( m_content ) copy->m_body = m_content->stream();

	return copy;
}

JSValueHandle Request::text( const JSObject& receiver )
{
	return consumeBody( receiver, m_body, readResponseText );
}

JSValueHandle Request::json( const JSObject& receiver )
{
	return consumeBody( receiver, m_body, readJson );
}

JSValueHandle Request::arrayBuffer( const JSObject& receiver )
{
	return consumeBody( receiver, m_body, readArrayBuffer );
}

JSValueHandle Request::bytes( const JSObject& receiver )
{
	return consumeBody( receiver, m_body, readUint8Array );
}

static folly::coro::Task< std::shared_ptr< Blob > > readBlob(
	std::shared_ptr< ByteStreamSource > source,
	std::string type )
{
	const auto bytes { co_await readResponseBytes( std::move( source ) ) };
	co_return std::make_shared< Blob >( folly::IOBuf::copyBuffer( bytes.data(), bytes.size() ), std::move( type ) );
}

JSValueHandle Request::blob( const JSObject& receiver )
{
	auto type { m_headers->combined( "Content-Type" ).value_or( "" ) };
	return consumeBody(
		receiver,
		m_body,
		[ &type ]( std::shared_ptr< ByteStreamSource > source )
		{ return readBlob( std::move( source ), std::move( type ) ); } );
}

static JSValue constructRequest( JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* args )
{
	if ( argc < 1 ) return JS_ThrowTypeError( ctx, "Request requires a URL or Request" );

	std::optional< JSValueHandle > init {};
	if ( argc > 1 ) init = JSValueHandle::duplicateOf( ctx, args[ 1 ] );

	auto request_e { Request::create( JSValueHandle::duplicateOf( ctx, args[ 0 ] ), init ) };
	if ( !request_e.has_value() ) return std::move( request_e.error() ).raise( ctx );

	const JSValueHandle prototype { ctx, JS_GetPropertyStr( ctx, new_target, "prototype" ) };
	if ( prototype.isException() ) return JS_EXCEPTION;

	return wrapNativeObject< Request >( ctx, std::move( *request_e ), prototype.get() );
}

std::expected< void, JSException > Request::install( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	return installClassBindings< Request >( runtime, checkedBindingCallback< constructRequest >, 1 )
	    .and_then( [ &runtime ] { return tagPrototype< Request >( runtime ); } );
}

} // namespace idhan::js::fetch
