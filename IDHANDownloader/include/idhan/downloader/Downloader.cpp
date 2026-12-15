#include "Downloader.hpp"

#include <folly/OperationCancelled.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "HttpUrl.hpp"
#include "ParserInstance.hpp"
#include "ParserRegistry.hpp"
#include "session/ParserDispatcher.hpp"
#include "session/ParserHost.hpp"
#include "session/SessionRequests.hpp"
#include "url/Url.hpp"

namespace idhan::downloader
{

struct DownloaderState
{
	std::shared_ptr< ParserRegistry > registry;
	js::JSExecutors executors;
	std::vector< std::shared_ptr< const RegisteredParser > > discoveries;

	DownloaderState( std::shared_ptr< ParserRegistry > registered, js::JSExecutors configured ) :
	  registry( std::move( registered ) ),
	  executors( std::move( configured ) )
	{
		if ( !registry ) throw std::invalid_argument { "Downloader requires a parser registry" };
		if ( !executors.js || !executors.work )
			throw std::invalid_argument { "Downloader requires JS and work executors" };

		discoveries = registry->discoveryParsers();
		if ( !executors.network ) executors.network = network::ctx();

		executors.network->addHostLanes( registry->hostLanes() );
	}

	RoutedURL route( std::string_view url )
	{
		auto parsed { parseHttpUrl( url ) };
		auto parser { registry->tryParseUrl( parsed ) };
		return { std::move( parsed ), std::move( parser ) };
	}

	bool learnHost( std::string_view parser, std::string_view origin, std::string_view url_class )
	{
		const auto parsed { parseHttpUrl( origin ) };
		auto lanes { registry->learnHost( parser, parsed, url_class ) };

		if ( !lanes ) return false;

		executors.network->addHostLanes( std::move( *lanes ) );
		return true;
	}

	folly::coro::Task<> importDirect( std::shared_ptr< ParserHost > host, ada::url_aggregator url )
	{
		co_await folly::coro::co_withExecutor(
			executors.work, importDirectUrl( executors.network, std::move( host ), std::move( url ) ) );
	}

	folly::coro::Task< bool > handleWithoutGenerator( const std::shared_ptr< ParserHost >& host, const URLMatch& match )
	{
		if ( match.identity.type == URLType::file )
			co_await importDirect( host, parseHttpUrl( match.identity.normalized ) );

		co_return true;
	}

	folly::coro::Task< bool > attempt(
		const RegisteredParser& registered,
		const std::shared_ptr< ParserHost >& host,
		const ada::url_aggregator& url,
		std::optional< URLMatch > match,
		const std::optional< GeneratorInvocation >& generator );
	folly::coro::Task< bool > dispatch(
		std::shared_ptr< js::IDHANJSRuntime > runtime,
		const RegisteredParser& registered,
		std::shared_ptr< ParserHost > host,
		const ada::url_aggregator& url,
		std::optional< URLMatch > match,
		const std::optional< GeneratorInvocation >& generator );

	[[nodiscard]] std::shared_ptr< const RegisteredParser > nextParser( const RoutedURL& routed ) const;
	folly::coro::Task< bool > runNext(
		RoutedURL& routed,
		const std::shared_ptr< ParserHost >& host,
		UnmatchedURL unmatched );
	folly::coro::Task< bool > run( std::string url, std::shared_ptr< ParserHost > host, UnmatchedURL unmatched );
};

folly::coro::Task< bool > DownloaderState::dispatch(
	std::shared_ptr< js::IDHANJSRuntime > runtime,
	const RegisteredParser& registered,
	std::shared_ptr< ParserHost > host,
	const ada::url_aggregator& url,
	std::optional< URLMatch > match,
	const std::optional< GeneratorInvocation >& generator )
{
	const auto parser { registered.script->createInstance(
		runtime, [ host ]( std::string target ) { return host->lookupUrl( std::move( target ) ); } ) };
	ParserDispatcher dispatcher { parser, registered.manifest, host };
	const auto& parser_id { registered.id };
	auto options { host->options( parser_id ) };
	if ( generator ) co_return co_await dispatcher.run( *generator, url, std::move( options ) );

	auto domain { parseHttpUrl( url.get_origin() ) };
	if ( !match )
	{
		auto result {
			co_await folly::coro::co_awaitTry( dispatcher.discover( normalizeQuery( url, true ), options ) )
		};
		if ( result.hasException() )
		{
			if ( result.exception().is_compatible_with< folly::OperationCancelled >() )
				result.exception().throw_exception();

			spdlog::debug( "Discovery probe failed for {} ({})", parser_id, result.exception().what() );
			co_return false;
		}

		const auto& discovered { result.value() };
		if ( !discovered ) co_return false;

		if ( !learnHost( parser_id, discovered->origin, discovered->url_class ) )
			throw std::runtime_error { "Discovery selected an unknown URL class: " + discovered->url_class };

		co_await folly::coro::co_withExecutor(
			executors.work, host->learnHost( parser_id, discovered->origin, discovered->url_class ) );
		domain = parseHttpUrl( discovered->origin );
		match = registry->matchClass( url, discovered->url_class );
		if ( !match ) co_return false;
		if ( !match->generator ) co_return co_await handleWithoutGenerator( host, *match );
	}

	co_return co_await dispatcher.run( *match, domain, std::move( options ) );
}

folly::coro::Task< bool > DownloaderState::attempt(
	const RegisteredParser& registered,
	const std::shared_ptr< ParserHost >& host,
	const ada::url_aggregator& url,
	std::optional< URLMatch > match,
	const std::optional< GeneratorInvocation >& generator )
{
	std::optional< std::string > job_error;
	auto runtime { std::make_shared< js::IDHANJSRuntime >( executors ) };
	runtime->progress = host->progressObserver();
	notifyProgress( runtime->progress, "item.parsing" );
	runtime->setJobErrorHandler(
		[ &job_error ]( JSContext* context, JSValueConst error )
		{
			if ( job_error ) return;

			job_error = js::JSException { js::JSValueHandle { context, JS_DupValue( context, error ) } }.describe();
		} );
	const auto result {
		co_await folly::coro::co_awaitTry( dispatch( runtime, registered, host, url, std::move( match ), generator ) )
	};
	const auto idle { co_await folly::coro::co_awaitTry( runtime->waitIdle() ) };
	co_await runtime->shutdown();
	runtime->enter();
	const bool handled { result.value() };
	idle.value();
	if ( job_error ) throw std::runtime_error { "Uncaught " + registered.id + " parser job exception: " + *job_error };

	co_return handled;
}

std::shared_ptr< const RegisteredParser > DownloaderState::nextParser( const RoutedURL& routed ) const
{
	if ( routed.generator ) return routed.generator_parser;

	if ( routed.parser ) return routed.parser->registered;

	if ( routed.next_discovery == discoveries.size() ) return nullptr;

	return discoveries[ routed.next_discovery ];
}

folly::coro::Task< bool > DownloaderState::runNext(
	RoutedURL& routed,
	const std::shared_ptr< ParserHost >& host,
	const UnmatchedURL unmatched )
{
	if ( routed.generator )
	{
		co_return co_await attempt( *routed.generator_parser, host, routed.url, std::nullopt, routed.generator );
	}

	auto& match { routed.parser };
	if ( match )
	{
		if ( !match->match.generator ) co_return co_await handleWithoutGenerator( host, match->match );

		const auto normalized { parseHttpUrl( match->match.identity.normalized ) };
		if ( !match->registered )
		{
			if ( !match->match.pattern.empty() )
			{
				spdlog::warn(
					"No installed parser for URL class {} (parser: {})",
					match->match.url_class,
					match->match.identity.parser );
				co_return false;
			}

			co_await importDirect( host, normalized );
			co_return true;
		}

		co_return co_await attempt( *match->registered, host, normalized, std::move( match->match ), std::nullopt );
	}

	if ( routed.next_discovery < discoveries.size() )
	{
		const auto& registered { *discoveries[ routed.next_discovery++ ] };
		co_return co_await attempt( registered, host, routed.url, std::nullopt, std::nullopt );
	}

	if ( unmatched == UnmatchedURL::return_unhandled ) co_return false;

	co_await importDirect( host, std::move( routed.url ) );
	co_return true;
}

folly::coro::Task< bool > DownloaderState::run(
	std::string url,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched )
{
	auto routed { route( url ) };
	while ( true )
	{
		const bool can_try_next_parser { routed.unclaimed() && nextParser( routed ) != nullptr };
		const bool handled { co_await runNext( routed, host, unmatched ) };
		if ( handled || !can_try_next_parser ) co_return handled;
	}
}

Downloader::Downloader( std::filesystem::path parser_dir, js::JSExecutors executors ) :
  Downloader( std::make_shared< ParserRegistry >( std::move( parser_dir ) ), std::move( executors ) )
{}

Downloader::Downloader( std::shared_ptr< ParserRegistry > registry, js::JSExecutors executors ) :
  m_state( std::make_shared< DownloaderState >( std::move( registry ), std::move( executors ) ) )
{}

folly::coro::Task< bool > Downloader::runOnExecutor(
	const std::shared_ptr< DownloaderState > state,
	std::string url,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched )
{
	if ( !host ) throw std::invalid_argument { "Downloader requires a parser host" };

	co_return co_await folly::coro::co_withExecutor(
		state->executors.js, state->run( std::move( url ), std::move( host ), unmatched ) );
}

RoutedURL Downloader::route( const std::string_view url ) const
{
	return m_state->route( url );
}

RoutedURL Downloader::route( GeneratorInvocation invocation ) const
{
	auto origin { parseHttpUrl( invocation.origin ) };
	auto registered { m_state->registry->requireParser( invocation.parser ) };
	return {
		.url = std::move( origin ), .generator_parser = std::move( registered ), .generator = std::move( invocation )
	};
}

std::vector< GeneratorInfo > Downloader::generators() const
{
	return m_state->registry->generators();
}

GeneratorInvocation Downloader::resolveGenerator( GeneratorRequest request ) const
{
	const auto key { generatorKey( request.parser, request.generator ) };
	auto invocation { resolveGenerator( key, std::move( request.params ), std::move( request.site_id ) ) };
	if ( invocation.parser != request.parser || invocation.generator != request.generator )
		throw std::invalid_argument { "Unknown generator: " + key };

	return invocation;
}

static std::string chooseSite(
	const ParserRegistry& registry,
	const RegisteredParser& parser,
	const ParserHandler& handler,
	std::optional< std::string > origin )
{
	const auto sites { registry.sitesFor( parser.id, handler.m_id ) };
	if ( sites.empty() ) throw std::invalid_argument { "No sites are available for generator: " + handler.m_id };

	if ( !origin && sites.size() == 1 ) origin = sites.front();

	if ( !origin ) throw std::invalid_argument { "A site_id is required for parser: " + parser.id };

	if ( !std::ranges::contains( sites, *origin ) )
		throw std::invalid_argument { "Unknown site for generator: " + *origin };

	return std::move( *origin );
}

std::string Downloader::resolveSite( const std::string_view key, std::optional< std::string > origin ) const
{
	const auto [ parser, handler ] { m_state->registry->requireGenerator( key ) };
	return chooseSite( *m_state->registry, parser, handler, std::move( origin ) );
}

GeneratorInvocation Downloader::resolveGenerator(
	const std::string_view key,
	GeneratorParameters parameters,
	std::optional< std::string > origin ) const
{
	const auto [ parser, handler ] { m_state->registry->requireGenerator( key ) };
	auto site { chooseSite( *m_state->registry, parser, handler, std::move( origin ) ) };

	URLCaptures params;
	for ( auto& [ name, value ] : parameters )
	{
		const auto definition { std::ranges::find_if(
			handler.m_parameters,
			[ &name ]( const Parameter& parameter )
			{ return std::visit( [ &name ]( const auto& entry ) { return entry.m_key == name; }, parameter ); } ) };
		if ( definition == handler.m_parameters.end() ) continue;

		if ( std::holds_alternative< StringParameter >( *definition ) )
		{
			auto* text { std::get_if< std::string >( &value ) };
			if ( !text ) throw std::invalid_argument { "Expected a string for generator parameter: " + name };

			if ( text->contains( '\0' ) ) throw std::invalid_argument { "Invalid generator parameter: " + name };

			params.emplace( name, std::move( *text ) );
		}
		else
		{
			const auto* number { std::get_if< std::int64_t >( &value ) };
			if ( !number ) throw std::invalid_argument { "Expected an integer for generator parameter: " + name };

			params.emplace( name, std::to_string( *number ) );
		}
	}

	ParserDispatcher::validateParameters( handler, params );
	return { parser.id, handler.m_id, std::move( site ), std::move( params ) };
}

std::shared_ptr< const RegisteredParser > Downloader::nextParser( const RoutedURL& routed ) const
{
	return m_state->nextParser( routed );
}

folly::Executor::KeepAlive< folly::SequencedExecutor > Downloader::jsExecutor() const
{
	return m_state->executors.js;
}

folly::coro::Task< bool > Downloader::runNext(
	RoutedURL& routed,
	const std::shared_ptr< ParserHost >& host,
	const UnmatchedURL unmatched ) const
{
	return m_state->runNext( routed, host, unmatched );
}

folly::coro::Task< bool > Downloader::runImport(
	std::shared_ptr< ParserHost > host,
	UrlImport job,
	folly::CancellationToken cancellation ) const
{
	co_await folly::coro::co_withExecutor(
		m_state->executors.work,
		importUrl( m_state->executors.network, std::move( host ), std::move( job ), std::move( cancellation ) ) );
	co_return true;
}

std::shared_ptr< network::NetworkContext > Downloader::networkContext() const
{
	return m_state->executors.network;
}

bool Downloader::learnHost(
	const std::string_view parser,
	const std::string_view origin,
	const std::string_view url_class ) const
{
	return m_state->learnHost( parser, origin, url_class );
}

URLIdentity Downloader::identify( const std::string_view url ) const
{
	return m_state->registry->identify( parseHttpUrl( url ) );
}

std::optional< ParserOAuth > Downloader::oauthFor( const std::string_view parser ) const
{
	const auto registered { m_state->registry->findParser( parser ) };
	return registered ? registered->manifest.m_oauth : std::nullopt;
}

folly::coro::Task< bool > Downloader::run(
	std::string url,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched ) const
{
	return runOnExecutor( m_state, std::move( url ), std::move( host ), unmatched );
}

} // namespace idhan::downloader
