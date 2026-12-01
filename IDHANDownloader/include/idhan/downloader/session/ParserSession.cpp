#include "ParserSession.hpp"

#include <folly/String.h>
#include <folly/coro/Sleep.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>

#include "FollowAwaitable.hpp"
#include "FollowState.hpp"
#include "JsonBridge.hpp"
#include "ParserHost.hpp"
#include "ParserSite.hpp"
#include "SessionRequests.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/fetch/ReadableStream.hpp"
#include "idhan/downloader/bindings/fetch/StreamPromise.hpp"
#include "idhan/downloader/bindings/fetch/fetch.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/downloader/bindings/file/ImportableFile.hpp"
#include "idhan/io/IOUring.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"
#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"

namespace idhan::downloader
{

static constexpr std::int64_t longest_delay_milliseconds { 300000 };

static void defineString( const js::JSObject& object, const char* name, const std::string_view text )
{
	const auto& context { object.context() };
	const js::JSValueHandle value { context, JS_NewStringLen( context.get(), text.data(), text.size() ) };
	if ( value.isException() ) throw std::runtime_error { js::JSException::take( context ).describe() };

	js::requireJS( object.defineProperty( name, value ) );
}

static JSValue convertFromNative( JSContext* ctx, TextResponse&& result )
{
	const auto context { js::IDHANJSRuntime::fromContext( ctx )->sharedContext() };
	const auto object { js::requireJS( js::JSObject::create( context ) ) };
	const auto headers { js::requireJS( js::JSObject::create( context ) ) };
	for ( const auto& [ name, value ] : result.response.headers )
	{
		std::string key { name };
		folly::toLowerAscii( key );
		defineString( headers, key.c_str(), value );
	}

	js::requireJS( object.defineProperty( "headers", headers ) );
	js::requireJS(
		object.defineProperty( "status", js::JSValueHandle { context, JS_NewInt64( ctx, result.response.status ) } ) );
	defineString( object, "url", result.response.url );
	defineString( object, "body", result.text );
	return object.dupValue();
}

static JSValue convertFromNative( JSContext* ctx, ImportOutcome&& outcome )
{
	js::JSValueHandle object { ctx, JS_NewObject( ctx ) };
	if ( object.isException() ) return object.release();

	const int defined {
		JS_DefinePropertyValueStr( ctx, object.get(), "existing", JS_NewBool( ctx, outcome.existing ), JS_PROP_C_W_E )
	};
	if ( defined < 0 ) return JS_EXCEPTION;

	return object.release();
}

static std::optional< std::string > stringProperty( const js::JSObject& object, const char* name )
{
	const auto value { js::requireJS( object.getProperty( name ) ) };
	if ( value.isUndefined() ) return std::nullopt;

	if ( !value.isString() ) throw std::invalid_argument { std::string { "Expected a string property " } + name };

	return js::requireJS( value.toString() );
}

static js::JSObject objectOf( js::JSValueHandle value )
{
	return js::requireJS( js::JSObject::fromValue( std::move( value ) ) );
}

static folly::coro::Task< std::shared_ptr< js::ImportableFile > > downloadToFile(
	std::shared_ptr< network::NetworkContext > network,
	network::NetworkContext::Request request,
	std::string user_agent )
{
	auto body { co_await openResponseBody( std::move( network ), std::move( request ), std::move( user_agent ) ) };
	auto blob { co_await body->takeBlob( std::string {} ) };
	co_return std::make_shared< js::ImportableFile >( std::move( blob ) );
}

ParserSession::ParserSession( std::shared_ptr< ParserSite > site, ada::url_aggregator url, InvocationHooks hooks ) :
  m_site( std::move( site ) ),
  m_url( std::move( url ) ),
  m_hooks( std::move( hooks ) )
{}

network::NetworkContext::Request ParserSession::requestFor( const js::JSObject& options ) const
{
	const auto url_text { stringProperty( options, "url" ) };
	if ( !url_text ) throw std::invalid_argument { "A request requires a url" };

	const auto url { parseHttpUrl( *url_text, &m_url ) };
	network::NetworkContext::Request request { .url = std::string { url.get_href() } };
	const auto referer { stringProperty( options, "referer" ) };
	if ( referer ) addHeader( request, "Referer", *referer );

	auto headers_value { js::requireJS( options.getProperty( "headers" ) ) };
	if ( !headers_value.isUndefined() )
	{
		const auto headers { objectOf( std::move( headers_value ) ) };
		for ( const auto& atom : js::requireJS( headers.ownKeys() ) )
		{
			if ( !js::requireJS( headers.isOwnEnumerable( atom.get() ) ) ) continue;

			const auto key { js::requireJS( atom.toValue() ) };
			if ( !key.isString() ) continue;

			const auto value { js::requireJS( headers.getProperty( atom.get() ) ) };
			addHeader( request, js::requireJS( key.toString() ), js::requireJS( value.toString() ) );
		}
	}

	m_site->authorize( request );
	return request;
}

js::JSValueHandle ParserSession::request( js::JSValueHandle options ) const
{
	const auto object { objectOf( std::move( options ) ) };
	const auto& context { object.context() };
	const bool allow_errors { js::requireJS( object.getProperty( "allowHttpErrors" ) ).toBool() };
	const auto runtime { js::IDHANJSRuntime::fromContext( context.get() ) };
	auto task {
		requestText( runtime->networkContext(), requestFor( object ), m_site->host()->userAgent(), allow_errors )
	};
	return js::JSValueHandle { context, js::startPromise( context.get(), std::move( task ), {} ) };
}

js::JSValueHandle ParserSession::fetch( js::JSValueHandle input, std::optional< js::JSValueHandle > init ) const
{
	const auto& context { input.context() };
	auto request_e { js::fetch::fetchRequest( input, init ) };
	if ( !request_e.has_value() )
		return js::fetch::completeStreamPromise( context, std::unexpected { std::move( request_e.error() ) } );

	auto& request { *request_e };
	request.url = parseHttpUrl( request.url, &m_url ).get_href();
	if ( !request.hasHeader( "User-Agent" ) ) addHeader( request, "User-Agent", m_site->host()->userAgent() );
	m_site->authorize( request );
	return js::fetch::startFetch( context, std::move( request ) );
}

folly::coro::Task<> ParserSession::delay( const std::int64_t milliseconds ) const
{
	const auto clamped { std::clamp< std::int64_t >( milliseconds, 0, longest_delay_milliseconds ) };
	co_await folly::coro::sleep( std::chrono::milliseconds { clamped } );
}

static void mergeTags( Json::Value& destination, const Json::Value& inherited )
{
	if ( !inherited.isObject() ) return;

	if ( destination.isNull() ) destination = Json::Value { Json::objectValue };

	if ( !destination.isObject() ) throw std::invalid_argument { "Expected a tag object" };

	for ( const auto& name : inherited.getMemberNames() )
	{
		const auto& values { inherited[ name ] };
		if ( !values.isArray() ) continue;

		auto& tags { destination[ name ] };
		for ( const auto& tag : values )
		{
			if ( !tags.isNull() && !tags.isArray() ) throw std::invalid_argument { "Expected a tag array" };

			if ( std::find( tags.begin(), tags.end(), tag ) == tags.end() ) tags.append( tag );
		}
	}
}

static void requireDomainTags( const Json::Value& tags )
{
	if ( tags.isNull() ) return;

	if ( !tags.isObject() ) throw std::invalid_argument { "Tags must be an object of string arrays keyed by domain" };

	for ( const auto& domain : tags.getMemberNames() )
	{
		if ( domain.empty() ) throw std::invalid_argument { "A tag domain must not be empty" };

		if ( domain.find( '\0' ) != std::string::npos )
			throw std::invalid_argument { "A tag domain contains a NUL byte" };

		const auto& values { tags[ domain ] };
		if ( !values.isArray() ) throw std::invalid_argument { "Tags for domain " + domain + " must be an array" };

		for ( const auto& tag : values )
		{
			if ( !tag.isString() ) throw std::invalid_argument { "Tags for domain " + domain + " must be strings" };

			if ( tag.asString().find( '\0' ) != std::string::npos )
				throw std::invalid_argument { "A tag for domain " + domain + " contains a NUL byte" };
		}
	}
}

js::JSValueHandle ParserSession::queueFollow( js::JSValueHandle options ) const
{
	if ( !m_hooks.enqueue ) return follow( std::move( options ) );

	const auto context { options.context() };
	std::optional< std::string > url;
	Json::Value tags;
	if ( options.isString() )
	{
		url = js::requireJS( options.toString() );
	}
	else
	{
		const auto object { objectOf( std::move( options ) ) };
		url = stringProperty( object, "url" );
		tags = jsonFromJS( js::requireJS( object.getProperty( "tags" ) ) );
	}

	if ( !url ) throw std::invalid_argument { "A follow requires a url" };

	requireDomainTags( tags );
	mergeTags( tags, m_hooks.tags );
	const auto target { parseHttpUrl( *url, &m_url ) };
	const auto runtime { js::IDHANJSRuntime::fromContext( context.get() ) };
	auto state { m_hooks.enqueue( std::string { target.get_href() }, std::move( tags ), runtime ) };
	return { context,
	         js::convertFromNative( context.get(), std::make_shared< FollowAwaitable >( std::move( state ) ) ) };
}

js::JSValueHandle ParserSession::follow( js::JSValueHandle options ) const
{
	if ( m_hooks.enqueue )
	{
		const auto context { options.context() };
		const auto queued { queueFollow( std::move( options ) ) };
		if ( queued.isException() ) return queued.duplicate();

		return js::fetch::completeStreamPromise( context, js::JSValueHandle { context, JS_UNDEFINED } );
	}

	const auto object { objectOf( std::move( options ) ) };
	const auto& context { object.context() };
	const auto url_text { stringProperty( object, "url" ) };
	if ( !url_text ) throw std::invalid_argument { "A follow requires a url" };

	const auto target { parseHttpUrl( *url_text, &m_url ) };
	auto tags { jsonFromJS( js::requireJS( object.getProperty( "tags" ) ) ) };
	requireDomainTags( tags );
	const auto& host { m_site->host() };
	auto task { host->follow( std::string { target.get_href() }, std::move( tags ) ) };
	return js::JSValueHandle { context, js::startPromise( context.get(), std::move( task ), host ) };
}

js::JSValueHandle ParserSession::downloadFile(
	const js::JSObject& receiver,
	std::string url,
	std::optional< std::string > referer ) const
{
	const auto& context { receiver.context() };
	const auto target { parseHttpUrl( url, &m_url ) };
	network::NetworkContext::Request request { .url = std::string { target.get_href() } };
	if ( referer ) addHeader( request, "Referer", std::move( *referer ) );

	m_site->authorize( request );
	const auto runtime { js::IDHANJSRuntime::fromContext( context.get() ) };
	auto task { downloadToFile( runtime->networkContext(), std::move( request ), m_site->host()->userAgent() ) };
	return js::JSValueHandle { context, js::startPromise( context.get(), std::move( task ), {} ) };
}

class ImportRegistration
{
	std::shared_ptr< FollowState > m_completion;

  public:

	explicit ImportRegistration( std::shared_ptr< FollowState > completion ) : m_completion( std::move( completion ) )
	{
		if ( m_completion ) m_completion->beginWork();
	}

	~ImportRegistration()
	{
		if ( m_completion ) m_completion->endWork();
	}

	folly::coro::Task<> imported( const ImportOutcome& outcome )
	{
		if ( m_completion && !outcome.reported ) co_await m_completion->commitImport( outcome );
	}
};

static folly::coro::Task< ImportOutcome > importFromSession(
	std::shared_ptr< ParserHost > host,
	ParserImport file,
	std::unique_ptr< ImportRegistration > registration )
{
	const auto outcome { co_await host->importFile( std::move( file ) ) };
	co_await registration->imported( outcome );
	if ( !outcome.metadata_error.empty() ) throw std::runtime_error { outcome.metadata_error };

	co_return outcome;
}

js::JSValueHandle ParserSession::importFile( js::JSValueHandle file, js::JSValueHandle metadata ) const
{
	const auto& context { metadata.context() };
	auto description { jsonFromJS( metadata ) };
	if ( !description.isObject() ) throw std::invalid_argument { "Import metadata must be an object" };

	requireDomainTags( std::as_const( description )[ "tags" ] );
	const auto& filename { description[ "filename" ] };
	std::string name { filename.isString() ? filename.asString() : "" };
	std::shared_ptr< js::Blob > blob;
	const auto* blob_handle { js::bindingHandle< js::Blob >( file.get() ) };
	if ( blob_handle )
	{
		blob = blob_handle->m_instance;
	}
	else
	{
		const auto* file_handle { js::bindingHandle< js::ImportableFile >( file.context().get(), file.get() ) };
		if ( !file_handle ) return { context, JS_EXCEPTION };

		const auto& source { file_handle->m_instance };
		if ( !filename.isString() ) name = source->name();

		blob = source->finish();
	}
	if ( !blob ) throw std::invalid_argument { "The file has no contents" };

	const auto& host { m_site->host() };
	auto task { importFromSession(
		host,
		ParserImport {
			std::move( blob ), std::move( name ), std::move( description ), m_hooks.completion, m_hooks.tags },
		std::make_unique< ImportRegistration >( m_hooks.completion ) ) };
	return js::JSValueHandle { context, js::startPromise( context.get(), std::move( task ), host ) };
}

js::JSValueHandle ParserSession::setCookie( const js::JSObject& receiver, std::string name, std::string value ) const
{
	return m_site->setCookie( receiver, std::move( name ), std::move( value ) );
}

js::JSValueHandle ParserSession::setBasicAuth(
	const js::JSObject& receiver,
	std::string username,
	std::string password ) const
{
	return m_site->setBasicAuth( receiver, std::move( username ), std::move( password ) );
}

} // namespace idhan::downloader
