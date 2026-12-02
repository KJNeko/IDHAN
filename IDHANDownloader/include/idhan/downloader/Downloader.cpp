#include "Downloader.hpp"

#include <folly/OperationCancelled.h>
#include <spdlog/spdlog.h>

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

struct Downloader::State
{
	ParserRegistry registry;
	std::mutex registry_mutex;
	js::JSExecutors executors;
	std::vector< std::shared_ptr< ParserScript > > discoveries;

	State( std::filesystem::path parser_dir, js::JSExecutors configured ) :
	  registry( std::move( parser_dir ) ),
	  executors( std::move( configured ) ),
	  discoveries( registry.discoveryScripts() )
	{
		if ( !executors.js || !executors.work )
			throw std::invalid_argument { "Downloader requires JS and work executors" };

		if ( !executors.network ) executors.network = network::ctx();

		executors.network->addHostLanes( registry.hostLanes() );
	}

	std::optional< ParserInfo > matchUrl( const ada::url_aggregator& url )
	{
		const std::lock_guard lock { registry_mutex };
		return registry.tryParseUrl( url );
	}

	std::vector< URLClass > urlClassesFor( const ParserScript& script )
	{
		const std::lock_guard lock { registry_mutex };
		return registry.urlClassesFor( script );
	}

	Downloader::RoutedURL route( std::string_view url )
	{
		auto parsed { parseHttpUrl( url ) };
		auto parser { matchUrl( parsed ) };
		return { std::move( parsed ), std::move( parser ) };
	}

	[[nodiscard]] const ParserScript* nextParser( const RoutedURL& routed ) const;
	folly::coro::Task< bool > runNext(
		RoutedURL& routed,
		const std::shared_ptr< ParserHost >& host,
		UnmatchedURL unmatched );
	folly::coro::Task< bool > run( std::string url, std::shared_ptr< ParserHost > host, UnmatchedURL unmatched );
};

static folly::coro::Task< bool > dispatchURL(
	std::shared_ptr< js::IDHANJSRuntime > runtime,
	ParserDispatcher& dispatcher,
	const std::shared_ptr< ParserHost >& host,
	const ada::url_aggregator& url,
	std::optional< URLMatch > match )
{
	const auto& parser_id { dispatcher.manifest().m_id };
	auto options { host->options( parser_id ) };
	ParserInvocation invocation { .url = url, .domain = parseHttpUrl( url.get_origin() ) };
	if ( match )
	{
		invocation.url_class = match->url_class;
	}
	else
	{
		auto result { co_await folly::coro::co_awaitTry( dispatcher.discover( url, options ) ) };
		if ( result.hasException() )
		{
			if ( result.exception().is_compatible_with< folly::OperationCancelled >() )
				result.exception().throw_exception();

			spdlog::debug( "Discovery probe failed for {} ({})", parser_id, result.exception().what() );
			co_return false;
		}

		const auto& discovered { result.value() };
		if ( !discovered ) co_return false;

		invocation.domain = parseHttpUrl( discovered->origin );
		invocation.url_class = discovered->url_class;
		const auto& executors { runtime->executors().value() };
		co_await folly::coro::co_withExecutor(
			executors.work, host->learnHost( parser_id, discovered->origin, discovered->url_class ) );
	}

	invocation.options = std::move( options );
	const bool handled { co_await dispatcher.run( std::move( invocation ) ) };
	if ( match && !handled ) throw std::runtime_error { "Parser no longer matches the registered URL class" };

	co_return handled;
}

static folly::coro::Task< bool > dispatch(
	std::shared_ptr< js::IDHANJSRuntime > runtime,
	const ParserScript& script,
	std::vector< URLClass > url_classes,
	std::shared_ptr< ParserHost > host,
	const ada::url_aggregator& url,
	const std::optional< URLMatch >& match )
{
	const auto parser { script.createInstance(
		runtime, [ host ]( std::string target ) { return host->lookupUrl( std::move( target ) ); } ) };
	ParserDispatcher dispatcher { parser, std::move( url_classes ), host };
	co_return co_await dispatchURL( runtime, dispatcher, host, url, match );
}

static folly::coro::Task< bool > attempt(
	const js::JSExecutors& executors,
	const ParserScript& script,
	std::vector< URLClass > url_classes,
	const std::shared_ptr< ParserHost >& host,
	const ada::url_aggregator& url,
	std::optional< URLMatch > match )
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
		co_await folly::coro::co_awaitTry( dispatch( runtime, script, std::move( url_classes ), host, url, match ) )
	};
	const auto idle { co_await folly::coro::co_awaitTry( runtime->waitIdle() ) };
	co_await runtime->shutdown();
	runtime->enter();
	const bool handled { result.value() };
	idle.value();
	if ( job_error ) throw std::runtime_error { "Uncaught parser job exception: " + *job_error };

	co_return handled;
}

const ParserScript* Downloader::State::nextParser( const RoutedURL& routed ) const
{
	if ( routed.parser ) return routed.parser->script.get();

	if ( routed.next_discovery == discoveries.size() ) return nullptr;

	return discoveries[ routed.next_discovery ].get();
}

folly::coro::Task< bool > Downloader::State::runNext(
	RoutedURL& routed,
	const std::shared_ptr< ParserHost >& host,
	const UnmatchedURL unmatched )
{
	auto& match { routed.parser };
	if ( match )
	{
		const auto normalized { parseHttpUrl( match->match.identity.normalized ) };
		if ( !match->script )
		{
			const auto& parser_id { match->match.identity.parser };
			const auto reason { parser_id.empty() ? std::string { "has no parser" } :
			                                        "needs parser " + parser_id + ", which is not installed" };
			if ( !match->match.pattern.empty() )
				throw std::runtime_error { "URL class " + match->match.url_class + " " + reason };

			co_await folly::coro::co_withExecutor(
				executors.work, importDirectUrl( executors.network, host, normalized ) );
			co_return true;
		}

		auto url_classes { urlClassesFor( *match->script ) };
		co_return co_await attempt(
			executors, *match->script, std::move( url_classes ), host, normalized, std::move( match->match ) );
	}

	if ( routed.next_discovery < discoveries.size() )
	{
		if ( !routed.discovery_url ) routed.discovery_url = normalizeQuery( routed.url, true );

		const auto& script { discoveries[ routed.next_discovery++ ] };
		auto url_classes { urlClassesFor( *script ) };
		co_return co_await attempt(
			executors, *script, std::move( url_classes ), host, *routed.discovery_url, std::nullopt );
	}

	if ( unmatched == UnmatchedURL::return_unhandled ) co_return false;

	co_await folly::coro::co_withExecutor(
		executors.work, importDirectUrl( executors.network, host, std::move( routed.url ) ) );
	co_return true;
}

folly::coro::Task< bool > Downloader::State::run(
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
  m_state( std::make_shared< State >( std::move( parser_dir ), std::move( executors ) ) )
{}

folly::coro::Task< bool > Downloader::runOnExecutor(
	const std::shared_ptr< State > state,
	std::string url,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched )
{
	if ( !host ) throw std::invalid_argument { "Downloader requires a parser host" };

	co_return co_await folly::coro::co_withExecutor(
		state->executors.js, state->run( std::move( url ), std::move( host ), unmatched ) );
}

Downloader::RoutedURL Downloader::route( const std::string_view url ) const
{
	return m_state->route( url );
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
