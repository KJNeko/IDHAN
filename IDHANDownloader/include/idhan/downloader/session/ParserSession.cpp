#include "ParserSession.hpp"

#include <folly/coro/CurrentExecutor.h>
#include <folly/coro/Sleep.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <stdexcept>
#include <utility>

#include "JsonBridge.hpp"
#include "ParserHost.hpp"
#include "ParserSite.hpp"
#include "QueuedImport.hpp"
#include "SessionRequests.hpp"
#include "SessionValues.hpp"
#include "idhan/downloader/HttpUrl.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/ParserRegistry.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "idhan/downloader/bindings/fetch/ReadableStream.hpp"
#include "idhan/downloader/bindings/fetch/fetch.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/downloader/bindings/file/ImportableFile.hpp"
#include "idhan/downloader/bindings/promise/startPromise.hpp"
#include "idhan/downloader/bindings/reflect/BindingHandle.hpp"
#include "idhan/downloader/bindings/url/URL.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::downloader
{

static constexpr std::int64_t longest_delay_milliseconds { 300000 };

static std::shared_ptr< network::NetworkContext > networkOf( const std::shared_ptr< JSContext >& context )
{
	return js::IDHANJSRuntime::fromContext( context.get() )->networkContext();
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

static std::optional< std::string > urlText( const js::JSValueHandle& value )
{
	if ( value.isString() ) return js::requireJS( value.toString() );

	if ( const auto* url = js::bindingHandle< ::URL >( value.get() ) ) return std::string { url->m_instance->href() };

	return std::nullopt;
}

static std::optional< std::string > urlProperty( const js::JSObject& object, const char* name )
{
	const auto value { js::requireJS( object.getProperty( name ) ) };
	auto url { urlText( value ) };
	if ( !url && !value.isUndefined() )
		throw std::invalid_argument { std::format( "Expected a URL property {}", name ) };

	return url;
}

static folly::coro::Task< std::shared_ptr< js::ImportableFile > > downloadToFile(
	std::shared_ptr< network::NetworkContext > network,
	network::NetworkContext::Request request )
{
	auto blob { co_await downloadBlob( std::move( network ), std::move( request ) ) };
	co_return std::make_shared< js::ImportableFile >( std::move( blob ) );
}

ParserSession::ParserSession( std::shared_ptr< ParserSite > site, ada::url_aggregator url ) :
  m_site( std::move( site ) ),
  m_url( std::move( url ) )
{}

UnavailableSignal ParserSession::unavailable( std::string reason ) const
{
	if ( reason.empty() ) throw std::invalid_argument { "An unavailable item requires a reason" };

	return { std::move( reason ) };
}

static std::string parserUrlSpelling(
	const std::string_view url,
	const ada::url_aggregator& base,
	const std::string_view field )
{
	if ( tryParseHttpUrl( url ) ) return std::string { url };

	return std::string { parseHttpUrl( url, &base, field ).get_href() };
}

network::NetworkContext::Request ParserSession::requestFor(
	const std::string_view url,
	std::optional< std::string > referer,
	const js::JSValueHandle& headers ) const
{
	network::NetworkContext::Request request { .url = parserUrlSpelling( url, m_url, "parser request URL" ) };
	js::requireJS( js::fetch::appendHeaders( request, headers ) );
	if ( referer )
	{
		if ( request.hasHeader( "Referer" ) ) throw std::invalid_argument { "Multiple Referer headers" };
		addHeader( request, "Referer", std::move( *referer ) );
	}

	m_site->authorize( request );
	request.progress = m_site->host()->progressObserver();
	return request;
}

network::NetworkContext::Request ParserSession::requestFor(
	const js::JSObject& options,
	std::optional< std::string > referer ) const
{
	const auto url { urlProperty( options, "url" ) };
	if ( !url ) throw std::invalid_argument { "A request requires a url" };

	const auto headers { js::requireJS( options.getProperty( "headers" ) ) };
	return requestFor( *url, std::move( referer ), headers );
}

folly::coro::Task<> ParserSession::delay( const std::int64_t milliseconds ) const
{
	const auto clamped { std::clamp< std::int64_t >( milliseconds, 0, longest_delay_milliseconds ) };
	co_await folly::coro::sleep( std::chrono::milliseconds { clamped } );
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

static void requireText( const Json::Value& value, const std::string_view field )
{
	if ( !value.isString() || value.asString().empty() )
		throw std::invalid_argument { std::format( "{} must be a non-empty string", field ) };

	if ( value.asString().contains( '\0' ) )
		throw std::invalid_argument { std::format( "{} contains a NUL byte", field ) };
}

static void requireAnnotations( const Json::Value& annotations )
{
	if ( annotations.isNull() ) return;

	if ( !annotations.isArray() ) throw std::invalid_argument { "annotations must be an array" };

	for ( const auto& annotation : annotations )
	{
		if ( !annotation.isObject() ) throw std::invalid_argument { "An annotation must be an object" };

		for ( const auto* field : { "top_left_x", "top_left_y", "width", "height" } )
		{
			if ( !annotation[ field ].isInt() )
				throw std::invalid_argument { std::format( "An annotation's {} must be a 32-bit integer", field ) };
		}

		const auto& text { annotation[ "text" ] };
		if ( !text.isString() ) throw std::invalid_argument { "An annotation's text must be a string" };

		if ( text.asString().contains( '\0' ) )
			throw std::invalid_argument { "An annotation's text contains a NUL byte" };
	}
}

static Json::Value recommendedSubscriptions( const Json::Value& recommendations, const ParserSite& site )
{
	if ( !recommendations.isArray() ) throw std::invalid_argument { "recommendedSubscriptions must be an array" };

	const std::string origin { site.origin().get_origin() };
	Json::Value resolved { Json::arrayValue };
	for ( const auto& recommendation : recommendations )
	{
		if ( !recommendation.isObject() )
			throw std::invalid_argument { "A recommended subscription must be an object" };

		const auto& generator { recommendation[ "generator" ] };
		requireText( generator, "A recommended subscription's generator" );

		const auto& params { recommendation[ "params" ] };
		if ( !params.isObject() )
			throw std::invalid_argument { "A recommended subscription's params must be an object" };

		Json::Value parameters { Json::objectValue };
		for ( const auto& name : params.getMemberNames() )
		{
			const auto& value { params[ name ] };
			if ( value.isString() )
			{
				requireText( value, "Recommended subscription parameter " + name );
				parameters[ name ] = value;
			}
			else if ( value.isIntegral() )
				parameters[ name ] = Json::Int64 { value.asInt64() };
			else
				throw std::invalid_argument {
					"Recommended subscription parameter " + name + " must be a string or an integer"
				};
		}

		Json::Value entry { Json::objectValue };
		entry[ "generator" ] = generatorKey( site.parser(), generator.asString() );
		entry[ "origin" ] = origin;
		entry[ "params" ] = std::move( parameters );

		const auto& label { recommendation[ "label" ] };
		if ( !label.isNull() )
		{
			requireText( label, "A recommended subscription's label" );
			entry[ "label" ] = label;
		}

		resolved.append( std::move( entry ) );
	}

	return resolved;
}

js::JSValueHandle ParserSession::queueFollow( js::JSValueHandle options ) const
{
	const auto context { options.context() };
	auto url { urlText( options ) };
	Json::Value tags;
	if ( !url )
	{
		const auto object { objectOf( std::move( options ) ) };
		url = urlProperty( object, "url" );
		tags = jsonFromJS( js::requireJS( object.getProperty( "tags" ) ) );
	}

	if ( !url ) throw std::invalid_argument { "A follow requires a url" };

	requireDomainTags( tags );
	auto target { parserUrlSpelling( *url, m_url, "queueFollow URL" ) };
	const auto& host { m_site->host() };
	auto task { host->follow( std::move( target ), std::move( tags ) ) };
	return js::startPromise( context, std::move( task ), host );
}

DeadSubscriptionSignal SessionSubscription::dead( std::string reason ) const
{
	if ( reason.empty() ) throw std::invalid_argument { "A dead subscription requires a reason" };
	return { std::move( reason ) };
}

js::JSValueHandle SessionSubscription::setCheckpoint( const js::JSObject& receiver, js::JSValueHandle checkpoint ) const
{
	if ( !checkpoint.isObject() || js::requireJS( checkpoint.isArray() ) )
		throw std::invalid_argument { "The checkpoint must be a JSON object" };

	const auto json { js::requireJS( checkpoint.stringifyJson() ) };
	if ( json.isUndefined() ) throw std::invalid_argument { "The checkpoint must be JSON serializable" };

	auto task { m_host->setSubscriptionCheckpoint( js::requireJS( json.toString() ) ) };
	return js::startPromise( receiver.context(), std::move( task ), m_host );
}

js::JSValueHandle ParserSession::seenUrl( const js::JSObject& receiver, std::string url ) const
{
	const auto target { parseHttpUrl( url, &m_url, "seenUrl URL" ) };
	const auto& host { m_site->host() };
	auto task { host->seenUrl( std::string { target.get_href() } ) };
	return js::startPromise( receiver.context(), std::move( task ), host );
}

js::JSValueHandle ParserSession::urlInfo( const js::JSObject& receiver, std::string url ) const
{
	const auto target { parseHttpUrl( url, &m_url, "urlInfo URL" ) };
	const auto& host { m_site->host() };
	auto task { host->lookupUrl( std::string { target.get_href() } ) };
	return js::startPromise( receiver.context(), std::move( task ), host );
}

js::JSValueHandle ParserSession::downloadFile(
	const js::JSObject& receiver,
	std::string url,
	std::optional< std::string > referer ) const
{
	const auto& context { receiver.context() };
	auto request { requestFor( url, std::move( referer ) ) };
	request.file_download = true;
	auto task { downloadToFile( networkOf( context ), std::move( request ) ) };
	return js::startPromise( context, std::move( task ) );
}

static folly::coro::Task< std::shared_ptr< QueuedImport > > submitUrlImport(
	std::shared_ptr< network::NetworkContext > network,
	std::shared_ptr< ParserHost > host,
	UrlImport job )
{
	if ( auto queued { co_await host->queueUrlImport( job ) } ) co_return queued;

	const auto& cancellation { co_await folly::coro::co_current_cancellation_token };
	co_await importUrl( std::move( network ), std::move( host ), std::move( job ), cancellation );
	co_return QueuedImport::settled( { .state = ImportState::completed } );
}

js::JSValueHandle ParserSession::importFile( js::JSValueHandle file, js::JSValueHandle metadata ) const
{
	const auto& context { metadata.context() };
	auto description { jsonFromJS( metadata ) };
	if ( !description.isObject() ) throw std::invalid_argument { "Import metadata must be an object" };

	requireDomainTags( std::as_const( description )[ "tags" ] );
	requireAnnotations( std::as_const( description )[ "annotations" ] );
	if ( const auto& recommended { std::as_const( description )[ "recommendedSubscriptions" ] }; !recommended.isNull() )
		description[ "recommendedSubscriptions" ] = recommendedSubscriptions( recommended, *m_site );

	const auto& filename { description[ "filename" ] };
	std::string name { filename.isString() ? filename.asString() : "" };
	const auto& host { m_site->host() };
	std::shared_ptr< js::Blob > blob;
	if ( const auto* blob_handle = js::bindingHandle< js::Blob >( file.get() ) )
	{
		blob = blob_handle->m_instance;
	}
	else if ( const auto* file_handle = js::bindingHandle< js::ImportableFile >( file.get() ) )
	{
		const auto& source { file_handle->m_instance };
		if ( !filename.isString() ) name = source->name();

		blob = source->finish();
	}
	else
	{
		UrlImport job { {}, std::move( name ), std::move( description ) };
		if ( const auto url { urlText( file ) } )
			job.request = requestFor( *url, std::nullopt );
		else
		{
			const auto options { objectOf( std::move( file ) ) };
			auto referer { urlProperty( options, "referer" ) };
			const auto option { js::requireJS( options.getProperty( "refererRequired" ) ) };
			const bool required { option.isUndefined() ? referer.has_value() : option.toBool() };
			if ( required && !referer ) throw std::invalid_argument { "refererRequired needs a referer URL" };

			job.request = requestFor( options, referer );
			if ( required ) job.required_referer = std::move( referer );
		}

		auto task { submitUrlImport( networkOf( context ), host, std::move( job ) ) };
		return js::startPromise( context, std::move( task ), host );
	}
	if ( !blob ) throw std::invalid_argument { "The file has no contents" };

	auto task {
		importChecked( host, ParserImport { std::move( blob ), std::move( name ), std::move( description ) } )
	};
	return js::startPromise( context, std::move( task ), host );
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
