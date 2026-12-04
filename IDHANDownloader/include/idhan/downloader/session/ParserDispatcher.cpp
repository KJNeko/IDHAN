#include "ParserDispatcher.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <variant>

#include "JsonBridge.hpp"
#include "ParserHost.hpp"
#include "ParserKeyValueStore.hpp"
#include "ParserSession.hpp"
#include "ParserSite.hpp"
#include "SessionRequests.hpp"
#include "idhan/downloader/bindings/conversions/convertFromNative.hpp"
#include "idhan/downloader/handles/JSMethod.hpp"
#include "idhan/downloader/handles/JSPromise.hpp"
#include "idhan/millisecondsSince.hpp"

namespace idhan::downloader
{

static constexpr std::int64_t max_safe_integer { 9007199254740991LL };
static constexpr int read_only_flags { JS_PROP_ENUMERABLE };
static constexpr std::array< const char*, 4 > site_properties { { "domain", "options", "secrets", "kv" } };

static js::JSObject objectOf( js::JSValueHandle value )
{
	return js::requireJS( js::JSObject::fromValue( std::move( value ) ) );
}

static js::JSValueHandle stringValue( const std::shared_ptr< JSContext >& context, const std::string_view text )
{
	js::JSValueHandle value { context, JS_NewStringLen( context.get(), text.data(), text.size() ) };
	if ( value.isException() ) throw std::runtime_error { js::JSException::take( context ).describe() };

	return value;
}

template < typename T >
static js::JSValueHandle wrapNative( const std::shared_ptr< JSContext >& context, std::shared_ptr< T > native )
{
	js::JSValueHandle value { context, js::convertFromNative( context.get(), std::move( native ) ) };
	if ( value.isException() ) throw std::runtime_error { js::JSException::take( context ).describe() };

	return value;
}

static folly::coro::Task< js::JSValueHandle > settle(
	std::shared_ptr< js::IDHANJSRuntime > runtime,
	js::JSValueHandle value )
{
	auto promise { js::JSPromise::tryFromValue( value.duplicate() ) };
	runtime->drainJobs();
	co_await runtime->waitIdle();
	runtime->enter();
	if ( !promise ) co_return std::move( value );

	if ( promise->state() == JS_PROMISE_PENDING )
		throw std::runtime_error { "Parser promise is pending with no native work" };

	auto result { std::move( *promise->settledValue() ) };
	if ( promise->state() == JS_PROMISE_REJECTED )
		throw std::runtime_error { js::JSException { std::move( result ) }.describe() };

	co_return result;
}

static bool matchesPattern(
	const std::shared_ptr< JSContext >& context,
	const std::string& pattern,
	const std::string& value )
{
	auto* ctx { context.get() };
	const auto global { js::requireJS( js::JSObject::global( context ) ) };
	const auto constructor { js::requireJS( global.getProperty( "RegExp" ) ) };
	const auto source { stringValue( context, pattern ) };
	JSValueConst arguments[] { source.get() };
	// The parameter definition supplies the expression, e.g. ^[0-9]+$ for a post ID.
	js::JSValueHandle expression { context, JS_CallConstructor( ctx, constructor.get(), 1, arguments ) };
	if ( expression.isException() ) throw std::runtime_error { js::JSException::take( context ).describe() };

	const auto test { js::requireJS( objectOf( std::move( expression ) ).getMethod( "test" ) ) };
	const auto text { stringValue( context, value ) };
	JSValueConst test_arguments[] { text.get() };
	return js::requireJS( test.call( 1, test_arguments ) ).toBool();
}

static bool isSignedDecimal( const std::string_view text )
{
	const auto digits { text.starts_with( '+' ) || text.starts_with( '-' ) ? text.substr( 1 ) : text };
	return !digits.empty()
	    && std::ranges::all_of( digits, []( const char digit ) { return digit >= '0' && digit <= '9'; } );
}

static void defineParameter( const js::JSObject& result, const URLCaptures& captures, const StringParameter& parameter )
{
	const auto& context { result.context() };
	const auto found { captures.find( parameter.m_key ) };
	std::optional< std::string > value {};
	if ( found != captures.end() ) value = found->second;

	const bool defaulted { !value && !parameter.m_default.empty() };
	if ( defaulted ) value = parameter.m_default;

	if ( !value )
	{
		if ( !parameter.optional ) throw std::invalid_argument { "Missing generator parameter: " + parameter.m_key };

		return;
	}

	const bool rejected { !parameter.m_pattern.empty() && !matchesPattern( context, parameter.m_pattern, *value ) };
	if ( rejected ) throw std::invalid_argument { "Invalid generator parameter: " + parameter.m_key };

	js::requireJS( result.defineProperty( parameter.m_key.c_str(), stringValue( context, *value ) ) );
}

static std::int64_t integerCapture( const std::string& text, const std::string& key )
{
	if ( !isSignedDecimal( text ) ) throw std::invalid_argument { "Invalid integer parameter: " + key };

	const auto digits { text.starts_with( '+' ) ? std::string_view { text }.substr( 1 ) : std::string_view { text } };
	std::int64_t value {};
	const auto [ end, error ] { std::from_chars( digits.data(), digits.data() + digits.size(), value ) };
	if ( error != std::errc {} ) throw std::invalid_argument { "Integer parameter out of range: " + key };

	return value;
}

static void defineParameter(
	const js::JSObject& result,
	const URLCaptures& captures,
	const IntegralParameter& parameter )
{
	const auto& context { result.context() };
	const auto found { captures.find( parameter.m_key ) };
	std::optional< std::int64_t > value { parameter.m_default };
	if ( found != captures.end() ) value = integerCapture( found->second, parameter.m_key );

	if ( !value )
	{
		if ( !parameter.optional ) throw std::invalid_argument { "Missing generator parameter: " + parameter.m_key };

		return;
	}

	const bool safe { *value >= -max_safe_integer && *value <= max_safe_integer };
	const bool in_range { safe && *value >= parameter.min && *value <= parameter.max };
	if ( !in_range ) throw std::invalid_argument { "Integer parameter out of range: " + parameter.m_key };

	const js::JSValueHandle number { context, JS_NewInt64( context.get(), *value ) };
	js::requireJS( result.defineProperty( parameter.m_key.c_str(), number ) );
}

static js::JSValueHandle parameterValues(
	const std::shared_ptr< JSContext >& context,
	const URLCaptures& captures,
	const std::vector< Parameter >& definitions )
{
	const auto result { objectOf( js::JSValueHandle { context, JS_NewObjectProto( context.get(), JS_NULL ) } ) };
	for ( const auto& definition : definitions )
		std::visit( [ & ]( const auto& parameter ) { defineParameter( result, captures, parameter ); }, definition );

	return result.duplicate();
}

ParserDispatcher::ParserDispatcher( std::shared_ptr< ParserInstance > parser, std::shared_ptr< ParserHost > host ) :
  m_parser( std::move( parser ) ),
  m_manifest( m_parser->manifest() ),
  m_host( std::move( host ) )
{}

void ParserDispatcher::construct(
	ParserDispatchSite& site,
	const ada::url_aggregator& domain,
	const Json::Value& options,
	const Json::Value& secrets )
{
	const auto& runtime { m_parser->runtime() };
	const auto context { runtime->sharedContext() };
	runtime->enter();
	site.native = std::make_shared< ParserSite >( m_host, m_manifest.m_id, domain );
	const auto object { objectOf( wrapNative( context, site.native ) ) };
	js::requireJS( object.defineProperty( "domain", stringValue( context, domain.get_origin() ), read_only_flags ) );
	js::requireJS( object.defineProperty( "options", jsonToJS( context, options ), read_only_flags ) );
	js::requireJS( object.defineProperty( "secrets", jsonToJS( context, secrets ), read_only_flags ) );
	const auto kv { std::make_shared< ParserKeyValueStore >( m_host, m_manifest.m_id ) };
	js::requireJS( object.defineProperty( "kv", wrapNative( context, kv ), read_only_flags ) );
	for ( const auto& cookie : m_manifest.m_cookies ) site.native->storeCookie( cookie.m_name, cookie.m_value );

	const auto parser_class { js::requireJS( m_parser->parserClass() ) };
	JSValueConst arguments[] { object.get() };
	js::JSValueHandle instance { context, JS_CallConstructor( context.get(), parser_class.get(), 1, arguments ) };
	if ( instance.isException() ) throw std::runtime_error { js::JSException::take( context ).describe() };

	site.object = object.duplicate();
	site.parser = std::move( instance );
}

folly::coro::Task<> ParserDispatcher::configure( ParserDispatchSite& site )
{
	const auto parser { objectOf( site.parser.duplicate() ) };
	const auto configure { js::requireJS( parser.getProperty( "configure" ) ) };
	if ( !configure.isFunction() ) co_return;

	const auto method { js::requireJS( parser.getMethod( "configure" ) ) };
	co_await settle( m_parser->runtime(), js::requireJS( method.call() ) );
}

folly::coro::Task< ParserDispatcher::Sites::iterator > ParserDispatcher::prepare(
	ada::url_aggregator domain,
	Json::Value options )
{
	auto [ entry, created ] { m_sites.try_emplace( std::string { domain.get_origin() } ) };
	auto& site { entry->second };
	if ( created )
	{
		try
		{
			const auto started { std::chrono::steady_clock::now() };
			spdlog::debug( "Preparing parser {} for {}", m_manifest.m_id, domain.get_origin() );
			const auto secrets { co_await m_host->secrets( std::string { domain.get_hostname() } ) };
			spdlog::debug( "Loaded {} secret field(s) for {}", secrets.size(), domain.get_hostname() );
			construct( site, domain, options, secrets );
			co_await configure( site );
			spdlog::debug(
				"Parser {} configured for {} in {} ms",
				m_manifest.m_id,
				domain.get_origin(),
				millisecondsSince( started ) );
		}
		catch ( ... )
		{
			site.failure = std::current_exception();
		}

		site.ready.post();
	}

	co_await site.ready;
	if ( site.failure ) std::rethrow_exception( site.failure );

	co_return entry;
}

js::JSValueHandle ParserDispatcher::sessionFor( const ParserDispatchSite& site, const ada::url_aggregator& url ) const
{
	const auto context { m_parser->runtime()->sharedContext() };
	const auto session { objectOf( wrapNative( context, std::make_shared< ParserSession >( site.native, url ) ) ) };
	const auto source { objectOf( site.object.duplicate() ) };
	for ( const auto* property : site_properties )
		js::requireJS(
			session.defineProperty( property, js::requireJS( source.getProperty( property ) ), read_only_flags ) );

	return session.duplicate();
}

folly::coro::Task< js::JSValueHandle > ParserDispatcher::call(
	const ParserDispatchSite& site,
	std::string method,
	js::JSValueHandle input,
	js::JSValueHandle session )
{
	const auto parser { objectOf( site.parser.duplicate() ) };
	const auto property { js::requireJS( parser.getProperty( method.c_str() ) ) };
	if ( !property.isFunction() ) throw std::runtime_error { "Parser method is missing: " + method };

	const auto handler { js::requireJS( parser.getMethod( method.c_str() ) ) };
	JSValueConst arguments[] { input.get(), session.get() };
	const auto started { std::chrono::steady_clock::now() };
	spdlog::debug( "Calling {}.{}", m_manifest.m_id, method );
	auto result { co_await settle( m_parser->runtime(), js::requireJS( handler.call( 2, arguments ) ) ) };
	spdlog::debug( "{}.{} settled in {} ms", m_manifest.m_id, method, millisecondsSince( started ) );
	co_return result;
}

const ParserHandler* ParserDispatcher::handlerFor( const std::string_view generator ) const
{
	const auto handler { std::ranges::find( m_manifest.m_handlers, generator, &ParserHandler::m_id ) };
	if ( handler == m_manifest.m_handlers.end() ) return nullptr;

	return &*handler;
}

folly::coro::Task< bool > ParserDispatcher::run(
	const URLMatch& match,
	const ada::url_aggregator& domain,
	Json::Value options )
{
	m_parser->runtime()->enter();
	const ParserHandler* handler {};
	if ( match.generator ) handler = handlerFor( *match.generator );

	if ( !handler )
	{
		spdlog::warn(
			"Parser {} does not provide generator {} for URL class {}",
			m_manifest.m_id,
			match.generator.value_or( match.pattern ),
			match.url_class );
		co_return false;
	}

	const std::optional url { parseHttpUrl( match.identity.normalized ) };
	co_await invoke( *handler, match.captures, domain, url, std::move( options ) );
	co_return true;
}

folly::coro::Task<> ParserDispatcher::invoke(
	const ParserHandler& handler,
	const URLCaptures& parameters,
	const ada::url_aggregator& domain,
	const std::optional< ada::url_aggregator >& url,
	Json::Value options )
{
	const auto entry { co_await prepare( domain, std::move( options ) ) };
	m_parser->runtime()->enter();
	const auto context { m_parser->runtime()->sharedContext() };
	const auto input { objectOf( js::JSValueHandle { context, JS_NewObject( context.get() ) } ) };
	if ( url ) js::requireJS( input.defineProperty( "url", stringValue( context, url->get_href() ) ) );

	js::requireJS( input.defineProperty( "domain", stringValue( context, domain.get_origin() ) ) );
	js::requireJS( input.defineProperty( "params", parameterValues( context, parameters, handler.m_parameters ) ) );
	auto session { sessionFor( entry->second, url ? *url : domain ) };
	co_await call( entry->second, handler.m_method, input.duplicate(), std::move( session ) );
}

void ParserDispatcher::validateParameters( const ParserHandler& handler, const URLCaptures& params )
{
	const auto runtime { std::make_shared< js::IDHANJSRuntime >() };
	parameterValues( runtime->sharedContext(), params, handler.m_parameters );
}

folly::coro::Task< bool > ParserDispatcher::run(
	const GeneratorInvocation& invocation,
	const ada::url_aggregator& domain,
	Json::Value options )
{
	const auto* handler { handlerFor( invocation.generator ) };
	if ( !handler ) throw std::invalid_argument { "Unknown generator: " + invocation.generator };
	if ( handler->m_url_only )
		throw std::invalid_argument { "Generator requires URL submission: " + invocation.generator };

	co_await invoke( *handler, invocation.params, domain, std::nullopt, std::move( options ) );
	co_return true;
}

folly::coro::Task< std::optional< DiscoveredSite > > ParserDispatcher::discover(
	ada::url_aggregator url,
	Json::Value options )
{
	m_parser->runtime()->enter();
	const auto origin { parseHttpUrl( url.get_origin() ) };
	for ( const auto& discovery : m_manifest.m_discoveries )
	{
		const auto entry { co_await prepare( origin, options ) };
		m_parser->runtime()->enter();
		const auto context { m_parser->runtime()->sharedContext() };
		const auto input { objectOf( js::JSValueHandle { context, JS_NewObject( context.get() ) } ) };
		js::requireJS( input.defineProperty( "url", stringValue( context, url.get_href() ) ) );
		auto session { sessionFor( entry->second, url ) };
		auto result { co_await call( entry->second, discovery.m_method, input.duplicate(), std::move( session ) ) };
		if ( result.isNull() ) continue;

		const auto found { objectOf( std::move( result ) ) };
		const auto found_origin { js::requireJS( found.getProperty( "origin" ) ) };
		if ( !found_origin.isString() ) throw std::runtime_error { "Discovery must return an origin or null" };

		const auto discovered { parseHttpUrl( js::requireJS( found_origin.toString() ) ) };
		if ( discovered.get_hostname() != url.get_hostname() )
			throw std::runtime_error { "Discovery changed the site hostname" };

		DiscoveredSite site { discovered.get_origin(), discovery.m_url_class };
		co_return site;
	}

	co_return std::nullopt;
}

} // namespace idhan::downloader
