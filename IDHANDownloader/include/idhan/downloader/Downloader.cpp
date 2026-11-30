#include "Downloader.hpp"

#include <folly/OperationCancelled.h>
#include <folly/ScopeGuard.h>
#include <folly/coro/AsyncScope.h>
#include <folly/coro/CurrentExecutor.h>
#include <spdlog/spdlog.h>

#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "ParserInstance.hpp"
#include "ParserRegistry.hpp"
#include "Session.hpp"
#include "session/FollowState.hpp"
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
	std::vector< std::shared_ptr< ParserScript > > scripts;
	std::vector< std::shared_ptr< ParserScript > > discoveries;

	State( std::filesystem::path parser_dir, js::JSExecutors configured ) :
	  registry( std::move( parser_dir ) ),
	  executors( std::move( configured ) ),
	  scripts( registry.scripts() ),
	  discoveries( registry.discoveryScripts() )
	{
		if ( !executors.js || !executors.work )
			throw std::invalid_argument { "Downloader requires JS and work executors" };

		if ( !executors.network ) executors.network = network::ctx();

		executors.network->addHostLanes( registry.hostLanes() );
	}

	std::optional< ParserInfo > matchUrl(
		const ada::url_aggregator& url,
		std::string_view parser = {},
		std::string_view url_class = {},
		bool discovered = false )
	{
		const std::lock_guard lock { registry_mutex };
		return registry.tryParseUrl( url, parser, url_class, discovered );
	}

	folly::coro::Task< bool > run( std::string url, std::shared_ptr< ParserHost > host, UnmatchedURL unmatched );
};

static folly::coro::Task< bool > dispatchURL(
	std::shared_ptr< js::IDHANJSRuntime > runtime,
	ParserDispatcher& dispatcher,
	const std::shared_ptr< ParserHost >& host,
	const ada::url_aggregator& url,
	std::optional< URLMatch > match,
	InvocationHooks hooks = {},
	const std::string_view selected_origin = {} )
{
	const auto& parser_id { dispatcher.manifest().m_id };
	auto options { host->options( parser_id ) };
	ParserInvocation invocation { .url = url, .domain = parseHttpUrl( url.get_origin() ) };
	if ( match )
	{
		invocation.url_class = match->url_class;
		if ( !selected_origin.empty() ) invocation.domain = parseHttpUrl( selected_origin );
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
	invocation.hooks = std::move( hooks );
	const bool handled { co_await dispatcher.run( std::move( invocation ) ) };
	if ( match && !handled ) throw std::runtime_error { "Parser no longer matches the registered URL class" };

	co_return handled;
}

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
	co_return co_await dispatchURL( runtime, dispatcher, host, url, match );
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
	auto match { matchUrl( parsed ) };
	if ( match )
	{
		const auto normalized { parseHttpUrl( match->match.identity.normalized ) };
		co_return co_await attempt( executors, *match->script, host, normalized, std::move( match->match ) );
	}

	const auto normalized { normalizeQuery( parsed, true ) };
	for ( const auto& script : discoveries )
	{
		const bool discovered { co_await attempt( executors, *script, host, normalized, std::nullopt ) };
		if ( discovered ) co_return true;
	}

	if ( unmatched == UnmatchedURL::return_unhandled ) co_return false;

	co_await folly::coro::co_withExecutor(
		executors.work, importDirectUrl( executors.network, std::move( host ), parsed ) );
	co_return true;
}

struct Downloader::SessionRun
{
	struct Parser
	{
		std::shared_ptr< js::IDHANJSRuntime > runtime;
		std::unique_ptr< ParserDispatcher > dispatcher;
	};

	std::shared_ptr< State > owner;
	std::shared_ptr< Session > session;
	std::shared_ptr< ParserHost > host;
	UnmatchedURL unmatched;
	std::map< const ParserScript*, Parser > parsers;
	std::size_t active {};
	std::shared_ptr< bool > request_deferred { std::make_shared< bool >( false ) };

	SessionRun(
		std::shared_ptr< State > state,
		std::shared_ptr< Session > queue,
		std::shared_ptr< ParserHost > parser_host,
		UnmatchedURL fallback ) :
	  owner( std::move( state ) ),
	  session( std::move( queue ) ),
	  host( std::move( parser_host ) ),
	  unmatched( fallback )
	{}

	Parser& parserFor( const ParserScript& script )
	{
		const auto found { parsers.find( &script ) };
		if ( found != parsers.end() ) return found->second;

		auto runtime {
			std::make_shared< js::IDHANJSRuntime >( owner->executors, session->m_changed, request_deferred )
		};
		const auto parser { script.createInstance(
			runtime, [ host = host ]( std::string url ) { return host->lookupUrl( std::move( url ) ); } ) };
		std::unique_ptr< ParserDispatcher > dispatcher;
		if ( parser->hasManifest() ) dispatcher = std::make_unique< ParserDispatcher >( parser, host, true );

		return parsers.emplace( &script, Parser { std::move( runtime ), std::move( dispatcher ) } ).first->second;
	}

	folly::coro::Task< bool > invoke( SessionEntry& entry )
	{
		InvocationHooks hooks {
			.enqueue =
				[ queue = std::weak_ptr< Session > { session } ]( std::string url, Json::Value tags )
			{
				const auto target { queue.lock() };
				if ( !target ) throw std::runtime_error { "Download session has ended" };

				const auto completion { std::make_shared< FollowState >( target->m_changed ) };
				if ( !target->enqueue(
						 { .url = std::move( url ), .tags = std::move( tags ), .completion = completion } ) )
					completion->finish( "already_explored" );

				return completion;
			},
			.completion = entry.completion,
			.tags = entry.tags
		};
		const auto request_url { parseHttpUrl( entry.url ) };
		bool discovered {};
		if ( !entry.origin.empty() )
		{
			const auto selected { parseHttpUrl( entry.origin ) };
			discovered = selected.get_hostname() == request_url.get_hostname()
			          && selected.get_origin() != request_url.get_origin();
		}
		const auto match { owner->matchUrl( request_url, entry.parser, entry.url_class, discovered ) };
		const auto normalized { parseHttpUrl( match ? match->match.identity.normalized : entry.normalized_url ) };
		if ( !entry.parser.empty() )
		{
			const bool available {
				match && match->match.identity.parser == entry.parser && match->match.url_class == entry.url_class
			};
			if ( !available )
			{
				entry.completion->finish( "unsupported", "Saved parser or URL class is unavailable" );
				spdlog::warn(
					"Retaining download with unavailable parser {} and URL class {}", entry.parser, entry.url_class );
				entry.deferred = true;
				co_return false;
			}
		}

		if ( match )
		{
			auto& parser { parserFor( *match->script ) };
			if ( parser.dispatcher )
				co_return co_await dispatchURL(
					parser.runtime, *parser.dispatcher, host, normalized, match->match, hooks, entry.origin );
		}
		else
		{
			for ( const auto& script : owner->discoveries )
			{
				auto& parser { parserFor( *script ) };
				const bool handled {
					co_await dispatchURL( parser.runtime, *parser.dispatcher, host, normalized, std::nullopt, hooks )
				};
				if ( handled ) co_return true;
			}
		}

		if ( unmatched == UnmatchedURL::return_unhandled ) co_return false;

		co_await folly::coro::co_withExecutor(
			owner->executors.work,
			importDirectUrl( owner->executors.network, host, request_url, entry.completion, entry.tags ) );
		co_return true;
	}

	folly::coro::Task<> process( SessionEntry entry )
	{
		{
			const std::lock_guard lock { session->m_mutex };
			session->m_running.insert( entry.normalized_url );
		}
		const auto finished { folly::makeGuard(
			[ this, &entry ]
			{
				{
					const std::lock_guard lock { session->m_mutex };
					session->m_running.erase( entry.normalized_url );
				}
				--active;
				session->m_changed->post();
			} ) };
		if ( !entry.completion ) entry.completion = std::make_shared< FollowState >( session->m_changed );

		const auto result { co_await folly::coro::co_awaitTry( invoke( entry ) ) };
		co_await entry.completion->waitImports();
		if ( result.hasException() )
		{
			if ( result.exception().is_compatible_with< network::RequestDeferred >() ) *request_deferred = true;
		}

		if ( entry.deferred || *request_deferred )
		{
			entry.completion->finish( "failed", "Host cooldown deferred the download until restart" );
			session->retainDeferred( entry );
			co_return;
		}

		if ( result.hasException() )
		{
			session->m_failed = true;
			const auto error { result.exception().what() };
			entry.completion->finish( "failed", std::string_view { error.data(), error.size() } );
			spdlog::error( "Downloader parser failed: {}", error.c_str() );
			co_return;
		}

		entry.completion->finish( result.value() ? "completed" : "unsupported" );
	}

	bool hasPendingParserWork() const
	{
		for ( const auto& [ script, parser ] : parsers )
		{
			if ( parser.runtime->hasPendingWork() ) return true;
		}

		return false;
	}

	static folly::coro::Task<> run( std::shared_ptr< SessionRun > execution )
	{
		auto& queue { *execution->session };
		for ( const auto& script : execution->owner->scripts ) (void)execution->parserFor( *script );
		folly::coro::AsyncScope work;
		for ( ;; )
		{
			queue.m_changed->reset();
			while ( auto entry = queue.claim() )
			{
				++execution->active;
				work.add(
					folly::coro::co_withExecutor(
						execution->owner->executors.js, execution->process( std::move( *entry ) ) ) );
				co_await folly::coro::co_reschedule_on_current_executor;
			}

			if ( execution->active == 0 && !execution->hasPendingParserWork() ) break;

			co_await *queue.m_changed;
		}

		co_await work.joinAsync();
		for ( auto& [ script, parser ] : execution->parsers )
		{
			co_await parser.runtime->shutdown();
			parser.runtime->enter();
			parser.dispatcher.reset();
		}
	}
};

Downloader::Downloader( std::filesystem::path parser_dir, js::JSExecutors executors ) :
  m_state( std::make_shared< State >( std::move( parser_dir ), std::move( executors ) ) )
{}

static folly::coro::Task<> runScheduledSession( folly::Executor::KeepAlive<> executor, folly::coro::Task<> task )
{
	co_await folly::coro::co_withExecutor( std::move( executor ), std::move( task ) );
}

folly::coro::Task<> Downloader::runSession(
	std::shared_ptr< Session > session,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched ) const
{
	if ( !session || !host ) throw std::invalid_argument { "Downloader requires a session and parser host" };

	auto execution { std::make_shared< SessionRun >( m_state, std::move( session ), std::move( host ), unmatched ) };
	return runScheduledSession( m_state->executors.js, SessionRun::run( std::move( execution ) ) );
}

URLIdentity Downloader::identify( const std::string_view url ) const
{
	const auto parsed { parseHttpUrl( url ) };
	auto match { m_state->matchUrl( parsed ) };
	if ( match ) return std::move( match->match.identity );

	const auto normalized { normalizeQuery( parsed, true ) };
	const std::string href { normalized.get_href() };
	return { href, href };
}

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
