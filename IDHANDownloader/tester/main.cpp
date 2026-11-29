#include <folly/CancellationToken.h>
#include <folly/ScopeGuard.h>
#include <folly/Singleton.h>
#include <folly/coro/AsyncScope.h>
#include <folly/coro/Baton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/coro/Sleep.h>
#include <folly/coro/WithCancellation.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <json/json.h>
#include <spdlog/pattern_formatter.h>
#include <spdlog/spdlog.h>
#include <unistd.h>

#include <ada.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>

#include "idhan/SHA256Hasher.hpp"
#include "idhan/downloader/ParserInstance.hpp"
#include "idhan/downloader/ParserRegistry.hpp"
#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/downloader/bindings/file/ImportableFile.hpp"
#include "idhan/downloader/bindings/reflect/install.hpp"
#include "idhan/io/IOUring.hpp"
#include "RunStatus.hpp"
#include "RunStatusSink.hpp"
#include "StatusView.hpp"

namespace idhan::downloader::tester
{

using namespace idhan::js;
using Network = network::NetworkContext;
using Clock = std::chrono::steady_clock;
using Stage = RunStatus::Stage;

static ada::url_aggregator parseUrl( std::string_view url, const ada::url_aggregator* base = nullptr )
{
	auto parsed_e { ada::parse< ada::url_aggregator >( url, base ) };
	if ( !parsed_e.has_value() ) throw std::invalid_argument { "Invalid URL" };

	auto& parsed { parsed_e.value() };
	if ( parsed.get_protocol() != "https:" && parsed.get_protocol() != "http:" )
		throw std::invalid_argument { "Expected an HTTP or HTTPS URL" };

	return std::move( parsed );
}

static JSObject asObject( JSValueHandle value )
{
	return requireJS( JSObject::fromValue( std::move( value ) ) );
}

static std::string stringProperty( const JSObject& object, const char* name, std::string fallback = {} )
{
	const auto value { requireJS( object.getProperty( name ) ) };
	if ( value.isUndefined() ) return fallback;

	if ( !value.isString() ) throw std::invalid_argument { std::string { "Expected a string property " } + name };

	return requireJS( value.toString() );
}

static void setString( const JSObject& object, const char* name, std::string_view text )
{
	const auto& context { object.context() };
	const JSValueHandle value { context, JS_NewStringLen( context.get(), text.data(), text.size() ) };
	if ( value.isException() ) throw std::runtime_error { JSException::take( context ).describe() };

	requireJS( object.defineProperty( name, value ) );
}

static void addHeader( Network::Request& request, std::string name, std::string value )
{
	constexpr std::string_view token {
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'*+-.^`_|~"
	};
	if ( name.empty() || name.find_first_not_of( token ) != std::string::npos )
		throw std::invalid_argument { "Invalid HTTP header name" };

	if ( std::ranges::any_of( value, []( unsigned char ch ) { return ( ch < 32 && ch != '\t' ) || ch == 127; } ) )
		throw std::invalid_argument { "Invalid HTTP header value" };

	request.headers.emplace_back( std::move( name ), std::move( value ) );
}

static std::string lowercase( std::string name )
{
	for ( auto& ch : name )
	{
		if ( ch >= 'A' && ch <= 'Z' ) ch = static_cast< char >( ch - 'A' + 'a' );
	}

	return name;
}

static folly::coro::Task< Network::Response > get( Network::Request request )
{
	auto network { network::ctx() };
	if ( std::ranges::none_of(
			 request.headers, []( const auto& header ) { return lowercase( header.first ) == "user-agent"; } ) )
		addHeader( request, "User-Agent", "IDHANDownloaderScriptTester/1.0" );

	for ( unsigned redirects {};; ++redirects )
	{
		auto response_e { co_await network->request( request ) };
		if ( !response_e.has_value() ) throw std::runtime_error { response_e.error() };

		auto& response { response_e.value() };
		if ( response.status != 301 && response.status != 302 && response.status != 303 && response.status != 307
		     && response.status != 308 )
			co_return std::move( response );

		const auto location { std::ranges::find_if(
			response.headers, []( const auto& header ) { return lowercase( header.first ) == "location"; } ) };
		if ( location == response.headers.end() ) co_return std::move( response );

		response.body->cancel();
		if ( redirects == 10 ) throw std::runtime_error { "Too many HTTP redirects" };

		const auto current { parseUrl( response.url ) };
		const auto target { parseUrl( location->second, &current ) };
		if ( current.get_origin() != target.get_origin() )
		{
			request.headers.clear();
			addHeader( request, "User-Agent", "IDHANDownloaderScriptTester/1.0" );
		}

		request.url = target.get_href();
	}
}

static void checkStatus( long status )
{
	if ( status < 200 || status >= 300 ) throw std::runtime_error { "HTTP " + std::to_string( status ) };
}

struct TextResponse
{
	Network::Response response;
	std::string text;
};

static folly::coro::Task< TextResponse > requestText( Network::Request request, bool allow_errors )
{
	auto response { co_await get( std::move( request ) ) };
	auto cancel { folly::makeGuard( [ &response ] { response.body->cancel(); } ) };
	if ( !allow_errors ) checkStatus( response.status );

	std::string text;
	for ( auto chunk = co_await response.body->read(); !chunk.empty(); chunk = co_await response.body->read() )
		text.append( reinterpret_cast< const char* >( chunk.data() ), chunk.size() );

	cancel.dismiss();
	co_return TextResponse { std::move( response ), std::move( text ) };
}

static JSValue convertFromNative( JSContext* context, TextResponse&& result )
{
	const auto runtime { IDHANJSRuntime::fromContext( context ) };
	auto object { requireJS( JSObject::create( runtime->sharedContext() ) ) };
	const auto headers { requireJS( JSObject::create( runtime->sharedContext() ) ) };
	for ( const auto& [ name, value ] : result.response.headers )
		setString( headers, lowercase( name ).c_str(), value );

	requireJS( object.defineProperty( "headers", headers ) );
	requireJS( object.defineProperty( "status", runtime->wrap( JS_NewInt64( context, result.response.status ) ) ) );
	setString( object, "url", result.response.url );
	setString( object, "body", result.text );
	return object.release();
}

struct ImportOutcome
{
	bool existing {};
};

static JSValue convertFromNative( JSContext* context, ImportOutcome result )
{
	JSValueHandle object { context, JS_NewObject( context ) };
	if ( object.isException() ) return object.release();

	if ( JS_DefinePropertyValueStr(
			 context, object.get(), "existing", JS_NewBool( context, result.existing ), JS_PROP_C_W_E )
	     < 0 )
		return JS_EXCEPTION;

	return object.release();
}

struct KeyValue
{
	std::string json;
	std::chrono::seconds lifetime;
	Clock::time_point expires;
};

struct Run
{
	std::deque< std::string > urls;
	std::set< std::string > seen;
	Json::Value secrets;
	Json::Value parser_options { Json::objectValue };
	std::map< std::pair< std::string, std::string >, KeyValue > kv;
	std::mutex import_mutex;
	std::set< SHA256 > hashes;
	std::atomic_bool failed {};
	std::shared_ptr< RunStatus > status { std::make_shared< RunStatus >() };
	std::size_t jobs { 4 };
	std::size_t running {};
	folly::coro::Baton changed {};

	ImportOutcome report( SHA256 hash, std::size_t bytes, const std::string& filename )
	{
		const std::scoped_lock lock { import_mutex };
		const bool inserted { hashes.insert( hash ).second };
		status->imported();
		spdlog::info( "SHA-256 {}  {} bytes  {}", hash.hex(), bytes, filename );
		return { .existing = !inserted };
	}
};

static folly::coro::Task< std::shared_ptr< fetch::ReadableStream > > openResponseStream( Network::Request request )
{
	auto response { co_await get( std::move( request ) ) };
	auto cancel { folly::makeGuard( [ &response ] { response.body->cancel(); } ) };
	checkStatus( response.status );

	auto stream { std::make_shared< fetch::ReadableStream >( response.body ) };
	cancel.dismiss();
	co_return stream;
}

static folly::coro::Task< ImportOutcome > hashImport(
	std::shared_ptr< Run > run,
	std::shared_ptr< fetch::ReadableStream > stream,
	std::string filename )
{
	try
	{
		auto source { stream->consume() };
		auto cancel { folly::makeGuard( [ &source ] { source->cancel(); } ) };
		SHA256Hasher hasher;
		std::size_t bytes {};
		for ( auto chunk = co_await source->read(); !chunk.empty(); chunk = co_await source->read() )
		{
			hasher.update( chunk );
			bytes += chunk.size();
		}

		cancel.dismiss();
		co_return run->report( hasher.finish(), bytes, filename );
	}
	catch ( const std::exception& error )
	{
		run->failed = true;
		spdlog::error( "Import failed for {} ({})", filename, error.what() );
		throw;
	}
}

static folly::coro::Task<> download( std::shared_ptr< Run > run, Network::Request request, std::string filename )
{
	auto stream { co_await openResponseStream( std::move( request ) ) };
	co_await hashImport( std::move( run ), std::move( stream ), std::move( filename ) );
}

class ParserHost
{
	std::shared_ptr< Run > m_run;
	ada::url_aggregator m_url;
	std::map< std::string, std::string > m_cookies {};

	Network::Request requestFor( const JSObject& options ) const
	{
		const auto url { parseUrl( stringProperty( options, "url" ), &m_url ) };
		Network::Request request { .url = std::string { url.get_href() } };
		auto referer { stringProperty( options, "referer" ) };
		if ( !referer.empty() ) addHeader( request, "Referer", std::move( referer ) );

		auto header_value { requireJS( options.getProperty( "headers" ) ) };
		if ( !header_value.isUndefined() )
		{
			const auto headers { asObject( std::move( header_value ) ) };
			for ( const auto& atom : requireJS( headers.ownKeys() ) )
			{
				if ( !requireJS( headers.isOwnEnumerable( atom.get() ) ) ) continue;

				const auto key { requireJS( atom.toValue() ) };
				if ( !key.isString() ) continue;

				const auto value { requireJS( headers.getProperty( atom.get() ) ) };
				addHeader( request, requireJS( key.toString() ), requireJS( value.toString() ) );
			}
		}

		std::string cookies;
		if ( url.get_origin() == m_url.get_origin() )
		{
			for ( const auto& [ name, value ] : m_cookies )
			{
				if ( !cookies.empty() ) cookies += "; ";
				cookies += name + "=" + value;
			}
		}

		if ( !cookies.empty() ) addHeader( request, "Cookie", std::move( cookies ) );

		return request;
	}

  public:

	ParserHost( std::shared_ptr< Run > run, ada::url_aggregator url ) :
	  m_run( std::move( run ) ),
	  m_url( std::move( url ) )
	{}

	[[= Method( "parserState" )]] JSValueHandle parserState( const JSObject& receiver ) const
	{
		return requireJS( receiver.getProperty( "state" ) );
	}

	[[= Method( "secrets" )]] JSValueHandle secrets( const JSObject& receiver ) const
	{
		std::string host { m_url.get_hostname() };
		while ( !m_run->secrets.isMember( host ) )
		{
			const auto dot { host.find( '.' ) };
			if ( dot == std::string::npos ) return requireJS( JSObject::create( receiver.context() ) );

			host.erase( 0, dot + 1 );
		}

		const auto json { Json::writeString( Json::StreamWriterBuilder {}, m_run->secrets[ host ] ) };
		return JSValueHandle {
			receiver.context(), JS_ParseJSON( receiver.context().get(), json.c_str(), json.size(), "<secrets>" )
		};
	}

	[[= Method( "kv" )]] JSValueHandle kv(
		const JSObject& receiver,
		std::string operation,
		std::string parser,
		std::string key,
		std::optional< JSValueHandle > value,
		std::optional< JSValueHandle > duration )
	{
		const auto& context { receiver.context() };
		auto entry_key { std::pair { std::move( parser ), std::move( key ) } };
		const auto now { Clock::now() };
		auto entry { m_run->kv.find( entry_key ) };
		if ( entry != m_run->kv.end() && entry->second.expires <= now )
		{
			m_run->kv.erase( entry );
			entry = m_run->kv.end();
		}

		if ( operation == "delete" )
			return JSValueHandle { context, JS_NewBool( context.get(), m_run->kv.erase( entry_key ) != 0 ) };

		if ( operation == "get" )
		{
			if ( entry == m_run->kv.end() ) return JSValueHandle { context };

			auto& stored { entry->second };
			stored.expires = now + stored.lifetime;
			return JSValueHandle {
				context, JS_ParseJSON( context.get(), stored.json.c_str(), stored.json.size(), "<kv>" )
			};
		}

		if ( operation != "set" || !value ) throw std::invalid_argument { "Invalid parser key-value operation" };

		auto json { requireJS( value->stringifyJson() ) };
		if ( json.isUndefined() ) throw std::invalid_argument { "Parser key-value entries must be JSON" };

		auto lifetime { std::chrono::seconds { 86400 } };
		if ( duration )
		{
			const auto seconds { requireJS( convertFromJS< std::int64_t >( context.get(), duration->get() ) ) };
			lifetime = std::chrono::seconds { std::clamp< std::int64_t >( seconds, 0, 3155760000LL ) };
		}

		m_run->kv.insert_or_assign(
			std::move( entry_key ), KeyValue { requireJS( json.toString() ), lifetime, now + lifetime } );
		return JSValueHandle { context };
	}

	[[= Method( "setCookie" )]] void setCookie( std::string name, std::string value )
	{
		m_cookies.insert_or_assign( std::move( name ), std::move( value ) );
	}

	[[= Method( "learnHost" )]] void learnHost( std::string origin, std::string url_class )
	{
		spdlog::info( "Discovered {} at {}", url_class, origin );
	}

	[[= Method( "follow" )]] void follow( JSValueHandle options )
	{
		const auto target { parseUrl( stringProperty( asObject( std::move( options ) ), "url" ), &m_url ) };
		m_run->urls.emplace_back( target.get_href() );
	}

	[[= Method( "request" )]] JSValueHandle request( JSValueHandle options )
	{
		const auto object { asObject( std::move( options ) ) };
		const auto& context { object.context() };
		const bool allow_errors { requireJS( object.getProperty( "allowHttpErrors" ) ).toBool() };
		return JSValueHandle {
			context, startPromise( context.get(), requestText( requestFor( object ), allow_errors ), {} )
		};
	}

	[[= Method( "delay" )]] folly::coro::Task<> delay( std::int64_t milliseconds ) const
	{
		co_await folly::coro::sleep(
			std::chrono::milliseconds { std::clamp< std::int64_t >( milliseconds, 0, 300000 ) } );
	}

	[[= Method( "requestStream" )]] JSValueHandle requestStream( JSValueHandle options )
	{
		const auto object { asObject( std::move( options ) ) };
		const auto& context { object.context() };
		return JSValueHandle { context, startPromise( context.get(), openResponseStream( requestFor( object ) ), {} ) };
	}

	[[= Method( "import" )]] JSValueHandle importFile( std::shared_ptr< ImportableFile > file, JSValueHandle metadata )
	{
		try
		{
			if ( !file ) throw std::invalid_argument { "Import requires an ImportableFile" };

			const auto object { asObject( std::move( metadata ) ) };
			auto filename { stringProperty( object, "filename", file->name() ) };
			auto stream { file->finish()->stream() };
			const auto& context { object.context() };
			JSValueHandle promise {
				context,
				startPromise( context.get(), hashImport( m_run, std::move( stream ), std::move( filename ) ), {} )
			};
			if ( promise.isException() ) m_run->failed = true;

			return promise;
		}
		catch ( const std::exception& error )
		{
			m_run->failed = true;
			spdlog::error( "Import failed ({})", error.what() );
			throw;
		}
	}
};

static JSObject bindHost(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	const std::shared_ptr< ParserHost >& native )
{
	const auto class_id { requireJS( registerBindingClass< ParserHost >( runtime, "ParserTesterHost" ) ) };
	const auto prototype { requireJS( JSObject::create( runtime->sharedContext() ) ) };
	requireJS( installPrototypeBindings< ParserHost >( prototype ) );
	requireJS( runtime->setClassProto( class_id, prototype ) );

	auto host { asObject( runtime->wrap( js::convertFromNative( runtime->context(), native ) ) ) };
	requireJS( host.defineProperty( "state", requireJS( JSObject::create( runtime->sharedContext() ) ) ) );
	return host;
}

static JSValue getOnlyFetch(
	JSContext* context,
	JSValueConst receiver,
	int argc,
	JSValueConst* argv,
	int,
	JSValue* data )
{
	if ( argc > 1 && !JS_IsUndefined( argv[ 1 ] ) )
		return JS_ThrowTypeError(
			context, "This runtime supports fetch(url) only; request options need streaming upload support" );

	return JS_Call( context, data[ 0 ], receiver, argc, argv );
}

static void limitFetch( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	const auto global { requireJS( JSObject::global( runtime->sharedContext() ) ) };
	const auto fetch { requireJS( global.getProperty( "fetch" ) ) };
	JSValueConst original[] { fetch.get() };
	const auto wrapper { runtime->wrap( JS_NewCFunctionData( runtime->context(), getOnlyFetch, 1, 0, 1, original ) ) };
	if ( wrapper.isException() ) throw std::runtime_error { JSException::take( runtime->sharedContext() ).describe() };

	requireJS( global.setProperty( "fetch", wrapper ) );
}

static folly::coro::Task< JSValueHandle > settle( std::shared_ptr< IDHANJSRuntime > runtime, JSValueHandle value )
{
	auto promise { JSPromise::tryFromValue( value.duplicate() ) };
	runtime->drainJobs();
	co_await runtime->waitIdle();
	runtime->enter();

	if ( !promise ) co_return std::move( value );

	if ( promise->state() == JS_PROMISE_PENDING )
		throw std::runtime_error { "Parser promise is pending with no native work" };

	auto result { std::move( *promise->settledValue() ) };
	if ( promise->state() == JS_PROMISE_REJECTED )
		throw std::runtime_error { JSException { std::move( result ) }.describe() };

	co_return result;
}

static folly::coro::Task< bool > invoke(
	std::shared_ptr< IDHANJSRuntime > runtime,
	std::shared_ptr< Run > run,
	const std::size_t status_run,
	const ParserScript& script,
	const ada::url_aggregator& url,
	const std::optional< URLMatch >& match )
{
	const auto parser { script.createInstance( runtime, {} ) };
	limitFetch( runtime );
	const auto native { std::make_shared< ParserHost >( run, url ) };
	const auto host { bindHost( runtime, native ) };
	const auto input { requireJS( JSObject::create( runtime->sharedContext() ) ) };
	const auto options { requireJS( JSObject::create( runtime->sharedContext() ) ) };
	setString( input, "url", url.get_href() );
	setString( input, "domain", url.get_origin() );
	setString( input, "operation", "__confirmed" );
	requireJS( input.defineProperty( "options", options ) );

	if ( !run->parser_options.empty() )
	{
		const auto json { Json::writeString( Json::StreamWriterBuilder {}, run->parser_options ) };
		const auto parser_options {
			runtime->wrap( JS_ParseJSON( runtime->context(), json.c_str(), json.size(), "<options>" ) )
		};
		if ( parser_options.isException() )
			throw std::runtime_error { JSException::take( runtime->sharedContext() ).describe() };

		requireJS( input.defineProperty( "parserOptions", parser_options ) );
	}

	if ( match )
	{
		spdlog::info( "Matched URL class {}", match->url_class );
		if ( !parser->hasEntry( "run" ) )
		{
			if ( !match->pattern.empty() ) throw std::runtime_error { "URL class has no executable parser" };

			co_await download( run, { .url = std::string { url.get_href() } }, std::string { url.get_pathname() } );
			co_return true;
		}

		setString( input, "urlClass", match->url_class );
		if ( !run->parser_options.empty() && parser->hasManifest() )
		{
			const auto id { parser->manifest().m_id };
			const auto overrides { asObject( requireJS( input.getProperty( "parserOptions" ) ) ) };
			const auto selected { requireJS( overrides.getProperty( id.c_str() ) ) };
			if ( selected.isObject() ) requireJS( input.defineProperty( "options", selected ) );
		}
	}
	else
	{
		if ( !parser->hasEntry( "probe" ) ) co_return false;

		auto result {
			co_await folly::coro::co_awaitTry( settle( runtime, requireJS( parser->invoke( "probe", input, host ) ) ) )
		};
		if ( result.hasException() )
		{
			spdlog::debug( "Discovery probe failed ({})", result.exception().what() );
			co_return false;
		}

		auto& value { result.value() };
		if ( value.isNull() ) co_return false;

		const auto discovery { asObject( std::move( value ) ) };
		const auto origin { stringProperty( discovery, "origin" ) };
		const auto url_class { stringProperty( discovery, "urlClass" ) };
		native->learnHost( origin, url_class );
		setString( input, "domain", origin );
		setString( input, "urlClass", url_class );
		const auto selected { requireJS( discovery.getProperty( "options" ) ) };
		if ( selected.isObject() ) requireJS( input.defineProperty( "options", selected ) );
	}

	co_await settle( runtime, requireJS( parser->invoke( "run", input, host ) ) );

	co_return true;
}

static folly::coro::Task< bool > attempt(
	JSExecutors executors,
	const std::shared_ptr< Run >& run,
	const std::size_t status_run,
	const ParserScript& script,
	const ada::url_aggregator& url,
	std::optional< URLMatch > match )
{
	auto runtime { std::make_shared< IDHANJSRuntime >( std::move( executors ) ) };
	runtime->enter();
	runtime->setJobErrorHandler(
		[ run ]( JSContext* context, JSValueConst error )
		{
			run->failed = true;
			const JSValueHandle value { context, JS_DupValue( context, error ) };
			auto text_e { value.toString() };
			spdlog::error( "Uncaught parser job exception ({})", text_e.has_value() ? *text_e : "<unprintable>" );
		} );
	const auto result { co_await folly::coro::co_awaitTry( invoke( runtime, run, status_run, script, url, match ) ) };
	co_await runtime->shutdown();
	runtime->enter();
	co_return result.value();
}

static folly::coro::Task<> processUrl(
	JSExecutors executors,
	ParserRegistry& parsers,
	std::shared_ptr< Run > run,
	std::vector< std::shared_ptr< ParserScript > > discoveries,
	std::string url )
{
	const auto finished { folly::makeGuard(
		[ run ]
		{
			--run->running;
			run->changed.post();
		} ) };
	const auto status_run { run->status->begin( url ) };
	try
	{
		const auto parsed { parseUrl( url ) };
		auto match { parsers.tryParseUrl( url ) };
		if ( match )
		{
			co_await attempt( executors, run, status_run, *match->script, parsed, std::move( match->match ) );
			run->status->end( status_run, Stage::finished );
			co_return;
		}

		bool discovered {};
		for ( const auto& script : discoveries )
		{
			discovered = co_await attempt( executors, run, status_run, *script, parsed, std::nullopt );
			if ( discovered ) break;
		}

		if ( !discovered )
		{
			spdlog::info( "No parser claimed {}. Trying a direct download.", url );
			run->status->stage( status_run, Stage::downloading, "direct" );
			co_await download( run, { .url = url }, std::string { parsed.get_pathname() } );
		}

		run->status->end( status_run, Stage::finished );
	}
	catch ( const std::exception& error )
	{
		spdlog::error( "Parser run failed for {} ({})", url, error.what() );
		run->failed = true;
		run->status->end( status_run, Stage::failed, error.what() );
	}
}

static void launch(
	folly::coro::CancellableAsyncScope& scope,
	const JSExecutors& executors,
	ParserRegistry& parsers,
	const std::shared_ptr< Run >& run,
	const std::vector< std::shared_ptr< ParserScript > >& discoveries,
	const folly::CancellationToken& token )
{
	while ( run->running < run->jobs )
	{
		if ( token.isCancellationRequested() ) return;

		if ( run->urls.empty() ) return;

		auto url { std::move( run->urls.front() ) };
		run->urls.pop_front();
		if ( !run->seen.insert( url ).second ) continue;

		++run->running;
		scope.add(
			folly::coro::co_withExecutor(
				executors.js, processUrl( executors, parsers, run, discoveries, std::move( url ) ) ) );
	}
}

static folly::coro::Task< int > process( JSExecutors executors, ParserRegistry& parsers, std::shared_ptr< Run > run )
{
	const auto& token { co_await folly::coro::co_current_cancellation_token };
	const auto discoveries { parsers.discoveryScripts() };
	folly::coro::CancellableAsyncScope scope { folly::CancellationToken { token } };
	for ( ;; )
	{
		launch( scope, executors, parsers, run, discoveries, token );
		run->status->queue( run->urls.size() );
		if ( run->running == 0 ) break;

		run->changed.reset();
		co_await run->changed;
	}

	co_await scope.joinAsync();
	spdlog::info( "Processed {} URL(s) and hashed {} import(s)", run->seen.size(), run->status->imports() );
	co_return run->failed ? EXIT_FAILURE : EXIT_SUCCESS;
}

static void usage( std::ostream& output )
{
	output << "Usage: IDHANDownloaderScriptTester [--parser-dir PATH] [--secrets FILE] [--no-tui] "
			  "[--jobs N] [--option PARSER.NAME=JSON]... URL...\n";
}

static void addParserOption( Json::Value& overrides, std::string_view argument )
{
	const auto separator { argument.find( '=' ) };
	const auto key { argument.substr( 0, separator ) };
	const auto dot { key.rfind( '.' ) };
	if ( separator == std::string_view::npos || dot == std::string_view::npos || dot == 0 || dot + 1 == key.size() )
		throw std::invalid_argument { "Expected --option PARSER.NAME=JSON" };

	const auto value_text { argument.substr( separator + 1 ) };
	Json::CharReaderBuilder builder;
	Json::CharReaderBuilder::strictMode( &builder.settings_ );
	builder[ "strictRoot" ] = false;
	const std::unique_ptr< Json::CharReader > reader { builder.newCharReader() };
	Json::Value value;
	if ( !reader->parse( value_text.data(), value_text.data() + value_text.size(), &value, nullptr ) )
		throw std::invalid_argument { "Expected a JSON value for --option " + std::string { key } };

	overrides[ std::string { key.substr( 0, dot ) } ][ std::string { key.substr( dot + 1 ) } ] = std::move( value );
}

static std::size_t parseJobs( const std::string_view text )
{
	std::size_t jobs {};
	const auto [ end, error ] { std::from_chars( text.data(), text.data() + text.size(), jobs ) };
	if ( error != std::errc {} || end != text.data() + text.size() || jobs == 0 )
		throw std::invalid_argument { "Expected a positive count after --jobs" };

	return jobs;
}

static std::filesystem::path defaultSecretsPath( const char* executable )
{
#ifdef __linux__
	std::error_code error;
	const auto path { std::filesystem::read_symlink( "/proc/self/exe", error ) };
	if ( !error ) return path.parent_path() / "secrets.json";

#endif
	return std::filesystem::weakly_canonical( executable ).parent_path() / "secrets.json";
}

static Json::Value readSecrets( const std::filesystem::path& file )
{
	std::ifstream input { file };
	if ( !input ) throw std::runtime_error { "Cannot open parser secrets file " + file.string() };

	Json::Value secrets;
	std::string errors;
	if ( !Json::parseFromStream( Json::CharReaderBuilder {}, input, &secrets, &errors ) || !secrets.isObject() )
		throw std::runtime_error { "Expected a JSON object in the parser secrets file" };

	for ( const auto& host : secrets.getMemberNames() )
	{
		if ( !secrets[ host ].isObject() )
			throw std::runtime_error { "Expected an object for each host in the secrets file" };
	}

	return secrets;
}

static int runInteractive( const JSExecutors& executors, ParserRegistry& parsers, const std::shared_ptr< Run >& run )
{
	const auto previous { spdlog::default_logger() };
	const auto logger {
		std::make_shared< spdlog::logger >( "tester", std::make_shared< RunStatusSink >( run->status ) )
	};
	logger->set_level( previous->level() );
	logger->set_formatter(
		std::make_unique< spdlog::pattern_formatter >(
			"[%H:%M:%S.%e] [%l] %v", spdlog::pattern_time_type::local, "" ) );
	spdlog::set_default_logger( logger );
	network::ctx()->setTransferListener( [ status = run->status ]( network::NetworkStatus::Transfer transfer )
	                                     { status->request( std::move( transfer ) ); } );

	folly::CancellationSource cancellation {};
	std::atomic_bool done {};
	int exit_code { EXIT_FAILURE };
	std::thread worker {
		[ & ]
		{
			try
			{
				exit_code = folly::coro::blockingWait(
					folly::coro::co_withExecutor(
						executors.js,
						folly::coro::co_withCancellation(
							cancellation.getToken(), process( executors, parsers, run ) ) ) );
			}
			catch ( const std::exception& error )
			{
				spdlog::error( "Run stopped ({})", error.what() );
			}

			run->status->finish( exit_code );
			done = true;
		}
	};

	runStatusView( *run->status );
	const bool interrupted { !done };
	if ( interrupted )
	{
		cancellation.requestCancellation();
		network::ctx()->shutdown();
	}

	worker.join();
	network::ctx()->setTransferListener( {} );
	spdlog::set_default_logger( previous );
	for ( const auto& line : run->status->logs() ) std::cout << line.text << '\n';

	if ( interrupted )
	{
		spdlog::warn( "Interrupted before the run finished" );
		return EXIT_FAILURE;
	}

	return exit_code;
}

static int runMain( int argc, char** argv )
{
	auto run { std::make_shared< Run >() };
	std::filesystem::path parser_dir { IDHAN_DOWNLOADER_PARSER_DIR };
	std::filesystem::path secrets;
	bool tui { true };
	for ( int index { 1 }; index < argc; ++index )
	{
		const std::string_view argument { argv[ index ] };
		if ( argument == "--help" )
		{
			usage( std::cout );
			return EXIT_SUCCESS;
		}

		if ( argument == "--parser-dir" || argument == "--secrets" )
		{
			auto& target { argument == "--parser-dir" ? parser_dir : secrets };
			if ( ++index == argc ) throw std::invalid_argument { "Expected a path after " + std::string { argument } };

			target = argv[ index ];
			continue;
		}

		if ( argument == "--jobs" )
		{
			if ( ++index == argc ) throw std::invalid_argument { "Expected a count after --jobs" };

			run->jobs = parseJobs( argv[ index ] );
			continue;
		}

		if ( argument == "--no-tui" )
		{
			tui = false;
			continue;
		}

		if ( argument == "--option" )
		{
			if ( ++index == argc ) throw std::invalid_argument { "Expected --option PARSER.NAME=JSON" };

			addParserOption( run->parser_options, argv[ index ] );
			continue;
		}

		if ( argument.starts_with( '-' ) )
			throw std::invalid_argument { "Unknown argument " + std::string { argument } };

		run->urls.emplace_back( parseUrl( argument ).get_href() );
	}

	if ( run->urls.empty() )
	{
		usage( std::cerr );
		return EXIT_FAILURE;
	}

	run->secrets = readSecrets( secrets.empty() ? defaultSecretsPath( argv[ 0 ] ) : secrets );

	folly::SingletonVault::singleton()->registrationComplete();
	IOUring::init();
	ParserRegistry parsers { std::move( parser_dir ) };
	network::ctx()->setHostLanes( parsers.hostLanes() );
	folly::CPUThreadPoolExecutor pool { 4 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const auto js { folly::SerialExecutor::create( work ) };
	const auto cleanup { folly::makeGuard( network::deinit ) };
	const JSExecutors executors { js, work };
	const bool interactive { tui && isatty( STDIN_FILENO ) == 1 && isatty( STDOUT_FILENO ) == 1 };
	if ( !interactive )
		return folly::coro::blockingWait( folly::coro::co_withExecutor( js, process( executors, parsers, run ) ) );

	return runInteractive( executors, parsers, run );
}

} // namespace idhan::downloader::tester

int main( int argc, char** argv )
{
	try
	{
		return idhan::downloader::tester::runMain( argc, argv );
	}
	catch ( const std::exception& error )
	{
		std::cerr << error.what() << '\n';
		return EXIT_FAILURE;
	}
}
