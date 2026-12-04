#include "Downloader.hpp"

#include <folly/OperationCancelled.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ParserInstance.hpp"
#include "ParserRegistry.hpp"
#include "session/ParserDispatcher.hpp"
#include "session/ParserHost.hpp"
#include "session/SessionRequests.hpp"

namespace idhan::downloader
{

struct DownloaderState
{
	ParserRegistry registry;
	std::mutex registry_mutex;
	js::JSExecutors executors;
	std::vector< std::shared_ptr< ParserScript > > discoveries;

	DownloaderState( std::filesystem::path parser_dir, js::JSExecutors configured ) :
	  registry( std::move( parser_dir ) ),
	  executors( std::move( configured ) ),
	  discoveries( registry.discoveryScripts() )
	{
		if ( !executors.js || !executors.work )
			throw std::invalid_argument { "Downloader requires JS and work executors" };

		if ( !executors.network ) executors.network = network::ctx();

		executors.network->addHostLanes( registry.hostLanes() );
	}

	RoutedURL route( std::string_view url )
	{
		auto parsed { parseHttpUrl( url ) };
		const std::lock_guard lock { registry_mutex };
		auto parser { registry.tryParseUrl( parsed ) };
		return { std::move( parsed ), std::move( parser ) };
	}

	std::optional< URLMatch > matchClass( const ada::url_aggregator& url, std::string_view url_class )
	{
		const std::lock_guard lock { registry_mutex };
		return registry.matchClass( url, url_class );
	}

	bool learnHost( std::string_view parser, std::string_view origin, std::string_view url_class )
	{
		const auto parsed { parseHttpUrl( origin ) };
		std::optional< network::HostLanes > lanes;
		{
			const std::lock_guard lock { registry_mutex };
			lanes = registry.learnHost( parser, parsed, url_class );
		}

		if ( !lanes ) return false;

		executors.network->addHostLanes( std::move( *lanes ) );
		return true;
	}

	folly::coro::Task< bool > attempt(
		const ParserScript& script,
		const std::shared_ptr< ParserHost >& host,
		const ada::url_aggregator& url,
		std::optional< URLMatch > match,
		const std::optional< GeneratorInvocation >& generator );
	folly::coro::Task< bool > dispatch(
		std::shared_ptr< js::IDHANJSRuntime > runtime,
		const ParserScript& script,
		std::shared_ptr< ParserHost > host,
		const ada::url_aggregator& url,
		std::optional< URLMatch > match,
		const std::optional< GeneratorInvocation >& generator );

	[[nodiscard]] const ParserScript* nextParser( const RoutedURL& routed ) const;
	folly::coro::Task< bool > runNext(
		RoutedURL& routed,
		const std::shared_ptr< ParserHost >& host,
		UnmatchedURL unmatched );
	folly::coro::Task< bool > run( std::string url, std::shared_ptr< ParserHost > host, UnmatchedURL unmatched );
};

folly::coro::Task< bool > DownloaderState::dispatch(
	std::shared_ptr< js::IDHANJSRuntime > runtime,
	const ParserScript& script,
	std::shared_ptr< ParserHost > host,
	const ada::url_aggregator& url,
	std::optional< URLMatch > match,
	const std::optional< GeneratorInvocation >& generator )
{
	const auto parser { script.createInstance(
		runtime, [ host ]( std::string target ) { return host->lookupUrl( std::move( target ) ); } ) };
	ParserDispatcher dispatcher { parser, host };
	const auto& parser_id { dispatcher.manifest().m_id };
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
		match = matchClass( url, discovered->url_class );
		if ( !match ) co_return false;
	}

	co_return co_await dispatcher.run( *match, domain, std::move( options ) );
}

folly::coro::Task< bool > DownloaderState::attempt(
	const ParserScript& script,
	const std::shared_ptr< ParserHost >& host,
	const ada::url_aggregator& url,
	std::optional< URLMatch > match,
	const std::optional< GeneratorInvocation >& generator )
{
	std::optional< std::string > job_error;
	auto runtime { std::make_shared< js::IDHANJSRuntime >( executors ) };
	runtime->setJobErrorHandler(
		[ &job_error ]( JSContext* context, JSValueConst error )
		{
			if ( job_error ) return;

			const js::JSValueHandle value { context, JS_DupValue( context, error ) };
			auto text_e { value.toString() };
			job_error = text_e.has_value() ? std::move( *text_e ) : "Unprintable parser job exception";
		} );
	const auto result {
		co_await folly::coro::co_awaitTry( dispatch( runtime, script, host, url, std::move( match ), generator ) )
	};
	const auto idle { co_await folly::coro::co_awaitTry( runtime->waitIdle() ) };
	co_await runtime->shutdown();
	runtime->enter();
	const bool handled { result.value() };
	idle.value();
	if ( job_error ) throw std::runtime_error { "Uncaught parser job exception: " + *job_error };

	co_return handled;
}

const ParserScript* DownloaderState::nextParser( const RoutedURL& routed ) const
{
	if ( routed.generator ) return routed.generator_script.get();

	if ( routed.parser ) return routed.parser->script.get();

	if ( routed.next_discovery == discoveries.size() ) return nullptr;

	return discoveries[ routed.next_discovery ].get();
}

folly::coro::Task< bool > DownloaderState::runNext(
	RoutedURL& routed,
	const std::shared_ptr< ParserHost >& host,
	const UnmatchedURL unmatched )
{
	if ( routed.generator )
	{
		co_return co_await attempt( *routed.generator_script, host, routed.url, std::nullopt, routed.generator );
	}

	auto& match { routed.parser };
	if ( match )
	{
		const auto normalized { parseHttpUrl( match->match.identity.normalized ) };
		if ( !match->script )
		{
			if ( !match->match.pattern.empty() )
			{
				spdlog::warn(
					"No installed parser for URL class {} (parser: {})",
					match->match.url_class,
					match->match.identity.parser );
				co_return false;
			}

			co_await folly::coro::co_withExecutor(
				executors.work, importDirectUrl( executors.network, host, normalized ) );
			co_return true;
		}

		co_return co_await attempt( *match->script, host, normalized, std::move( match->match ), std::nullopt );
	}

	if ( routed.next_discovery < discoveries.size() )
	{
		const auto& script { discoveries[ routed.next_discovery++ ] };
		co_return co_await attempt( *script, host, routed.url, std::nullopt, std::nullopt );
	}

	if ( unmatched == UnmatchedURL::return_unhandled ) co_return false;

	co_await folly::coro::co_withExecutor(
		executors.work, importDirectUrl( executors.network, host, std::move( routed.url ) ) );
	co_return true;
}

folly::coro::Task< bool > DownloaderState::run(
	std::string url,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched )
{
	auto routed { route( url ) };
	if ( routed.parser ) co_return co_await runNext( routed, host, unmatched );

	while ( routed.next_discovery < discoveries.size() )
	{
		const bool handled { co_await runNext( routed, host, unmatched ) };
		if ( handled ) co_return true;
	}

	co_return co_await runNext( routed, host, unmatched );
}

Downloader::Downloader( std::filesystem::path parser_dir, js::JSExecutors executors ) :
  m_state( std::make_shared< DownloaderState >( std::move( parser_dir ), std::move( executors ) ) )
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
	const std::lock_guard lock { m_state->registry_mutex };
	const auto* parser { m_state->registry.findParser( invocation.parser ) };
	if ( !parser ) throw std::invalid_argument { "Unknown parser: " + invocation.parser };

	return { .url = std::move( origin ), .generator_script = parser->script, .generator = std::move( invocation ) };
}

std::vector< GeneratorInfo > Downloader::generators() const
{
	const std::lock_guard lock { m_state->registry_mutex };
	return m_state->registry.generators();
}

GeneratorInvocation Downloader::resolveGenerator( GeneratorRequest request ) const
{
	std::unique_lock lock { m_state->registry_mutex };
	const auto* parser { m_state->registry.findParser( request.parser ) };
	if ( !parser ) throw std::invalid_argument { "Unknown parser: " + request.parser };

	const auto& handlers { parser->manifest.m_handlers };
	const auto handler { std::ranges::find( handlers, request.generator, &ParserHandler::m_id ) };
	if ( handler == handlers.end() ) throw std::invalid_argument { "Unknown generator: " + request.generator };
	if ( handler->m_url_only )
		throw std::invalid_argument { "Generator requires URL submission: " + request.generator };

	const auto sites { m_state->registry.sitesFor( request.parser, request.generator ) };
	lock.unlock();
	if ( sites.empty() ) throw std::invalid_argument { "No sites are available for generator: " + request.generator };

	auto origin { std::move( request.site_id ) };
	if ( !origin && sites.size() == 1 ) origin = sites.front();

	if ( !origin ) throw std::invalid_argument { "A site_id is required for parser: " + request.parser };

	if ( !std::ranges::contains( sites, *origin ) )
		throw std::invalid_argument { "Unknown site for generator: " + *origin };

	URLCaptures params;
	for ( auto& [ key, value ] : request.params )
	{
		const auto definition { std::ranges::find_if(
			handler->m_parameters,
			[ &key ]( const Parameter& parameter )
			{ return std::visit( [ &key ]( const auto& entry ) { return entry.m_key == key; }, parameter ); } ) };
		if ( definition == handler->m_parameters.end() )
			throw std::invalid_argument { "Unknown generator parameter: " + key };

		if ( std::holds_alternative< StringParameter >( *definition ) )
		{
			auto* text { std::get_if< std::string >( &value ) };
			if ( !text ) throw std::invalid_argument { "Expected a string for generator parameter: " + key };

			if ( text->contains( '\0' ) ) throw std::invalid_argument { "Invalid generator parameter: " + key };

			params.emplace( key, std::move( *text ) );
		}
		else
		{
			const auto* number { std::get_if< std::int64_t >( &value ) };
			if ( !number ) throw std::invalid_argument { "Expected an integer for generator parameter: " + key };

			params.emplace( key, std::to_string( *number ) );
		}
	}

	ParserDispatcher::validateParameters( *handler, params );
	return { std::move( request.parser ), std::move( request.generator ), std::move( *origin ), std::move( params ) };
}

const ParserScript* Downloader::nextParser( const RoutedURL& routed ) const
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

bool Downloader::learnHost(
	const std::string_view parser,
	const std::string_view origin,
	const std::string_view url_class ) const
{
	return m_state->learnHost( parser, origin, url_class );
}

URLIdentity Downloader::identify( const std::string_view url ) const
{
	auto routed { route( url ) };
	if ( routed.parser ) return std::move( routed.parser->match.identity );

	const auto normalized { normalizeQuery( std::move( routed.url ), true ) };
	const std::string href { normalized.get_href() };
	return { .normalized = href, .comparison_key = href };
}

folly::coro::Task< bool > Downloader::run(
	std::string url,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched ) const
{
	return runOnExecutor( m_state, std::move( url ), std::move( host ), unmatched );
}

} // namespace idhan::downloader
