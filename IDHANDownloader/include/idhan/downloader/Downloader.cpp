#include "Downloader.hpp"

#include <folly/OperationCancelled.h>
#include <spdlog/spdlog.h>

#include <stdexcept>
#include <utility>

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
	js::JSExecutors executors;
	std::vector< std::shared_ptr< ParserScript > > discoveries;

	State( std::filesystem::path parser_dir, js::JSExecutors configured ) :
	  registry( std::move( parser_dir ) ),
	  executors( std::move( configured ) ),
	  discoveries( registry.discoveryScripts() )
	{
		if ( !executors.js || !executors.work )
			throw std::invalid_argument { "Downloader requires JS and work executors" };

		if ( !executors.network ) executors.network = std::make_shared< network::NetworkContext >();

		executors.network->setHostLanes( registry.hostLanes() );
	}

	folly::coro::Task< bool > run( std::string url, std::shared_ptr< ParserHost > host, UnmatchedURL unmatched );
};

static folly::coro::Task< bool > dispatch(
	std::shared_ptr< js::IDHANJSRuntime > runtime,
	const ParserScript& script,
	std::shared_ptr< ParserHost > host,
	const ada::url_aggregator& url,
	const std::optional< URLMatch >& match )
{
	const auto parser { script.createInstance(
		runtime, [ host ]( std::string target ) { return host->lookupUrl( std::move( target ) ); } ) };
	if ( !parser->hasManifest() )
	{
		if ( !match ) co_return false;

		if ( !match->pattern.empty() ) throw std::runtime_error { "URL class has no executable parser" };

		co_await folly::coro::co_withExecutor(
			runtime->executors()->work, importDirectUrl( runtime->networkContext(), std::move( host ), url ) );
		co_return true;
	}

	ParserDispatcher dispatcher { parser, host };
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

static folly::coro::Task< bool > attempt(
	const js::JSExecutors& executors,
	const ParserScript& script,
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
	const auto result { co_await folly::coro::co_awaitTry( dispatch( runtime, script, host, url, match ) ) };
	co_await runtime->shutdown();
	runtime->enter();
	const bool handled { result.value() };
	if ( job_error ) throw std::runtime_error { "Uncaught parser job exception: " + *job_error };

	co_return handled;
}

folly::coro::Task< bool > Downloader::State::run(
	std::string url,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched )
{
	const auto parsed { parseHttpUrl( url ) };
	auto match { registry.tryParseUrl( parsed ) };
	if ( match ) co_return co_await attempt( executors, *match->script, host, parsed, std::move( match->match ) );

	for ( const auto& script : discoveries )
	{
		const bool discovered { co_await attempt( executors, *script, host, parsed, std::nullopt ) };
		if ( discovered ) co_return true;
	}

	if ( unmatched == UnmatchedURL::return_unhandled ) co_return false;

	co_await folly::coro::co_withExecutor(
		executors.work, importDirectUrl( executors.network, std::move( host ), parsed ) );
	co_return true;
}

Downloader::Downloader( std::filesystem::path parser_dir, js::JSExecutors executors ) :
  m_state( std::make_shared< State >( std::move( parser_dir ), std::move( executors ) ) )
{}

folly::coro::Task< bool > Downloader::run(
	std::string url,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched ) const
{
	return runOnExecutor( m_state, std::move( url ), std::move( host ), unmatched );
}

folly::coro::Task< bool > Downloader::runOnExecutor(
	std::shared_ptr< State > state,
	std::string url,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched )
{
	if ( !host ) throw std::invalid_argument { "Downloader requires a parser host" };

	co_return co_await folly::coro::co_withExecutor(
		state->executors.js, state->run( std::move( url ), std::move( host ), unmatched ) );
}

} // namespace idhan::downloader
