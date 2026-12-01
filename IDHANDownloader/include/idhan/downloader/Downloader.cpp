#include "Downloader.hpp"

#include <folly/OperationCancelled.h>
#include <folly/ScopeGuard.h>
#include <folly/coro/AsyncScope.h>
#include <folly/coro/CurrentExecutor.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <ranges>
#include <stdexcept>
#include <utility>

#include "ParserInstance.hpp"
#include "ParserRegistry.hpp"
#include "SensitiveQuery.hpp"
#include "Session.hpp"
#include "idhan/millisecondsSince.hpp"
#include "session/FollowState.hpp"
#include "session/ParserDispatcher.hpp"
#include "session/ParserHost.hpp"
#include "session/SessionPersistence.hpp"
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
		if ( hooks.completion )
			co_await hooks.completion->selectParser( parser_id, discovered->url_class, discovered->origin );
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

		const auto started { std::chrono::steady_clock::now() };
		auto runtime {
			std::make_shared< js::IDHANJSRuntime >( owner->executors, session->m_changed, request_deferred )
		};
		const auto parser { script.createInstance(
			runtime, [ host = host ]( std::string url ) { return host->lookupUrl( std::move( url ) ); } ) };
		std::unique_ptr< ParserDispatcher > dispatcher;
		if ( parser->hasManifest() )
		{
			dispatcher = std::make_unique< ParserDispatcher >( parser, host, true );
			spdlog::debug(
				"Parser runtime for {} ready in {} ms", parser->manifest().m_id, millisecondsSince( started ) );
		}

		return parsers.emplace( &script, Parser { std::move( runtime ), std::move( dispatcher ) } ).first->second;
	}

	static folly::coro::Task<> persistFollow(
		std::shared_ptr< Session > queue,
		SessionEntry entry,
		std::shared_ptr< FollowState > parent )
	{
		const auto finished { folly::makeGuard(
			[ &parent ]
			{
				if ( parent ) parent->endWork();
			} ) };
		const auto completion { entry.completion };
		try
		{
			queue->identify( entry );
			entry.id = co_await queue->m_persistence->enqueue( entry );
			if ( entry.id == 0 )
			{
				completion->finish( "already_explored" );
				co_return;
			}

			queue->schedule( std::move( entry ) );
		}
		catch ( const std::exception& error )
		{
			if ( parent )
				parent->failWork( error.what() );
			else
				spdlog::error( "Downloader follow could not be saved: {}", error.what() );

			completion->finish( "failed", error.what() );
		}
	}

	folly::coro::Task< bool > invoke( SessionEntry& entry )
	{
		InvocationHooks hooks {
			.enqueue =
				[ queue = std::weak_ptr< Session > { session }, parent_id = entry.id, parent = entry.completion ](
					std::string url, Json::Value tags, const std::shared_ptr< js::IDHANJSRuntime >& runtime )
			{
				const auto target { queue.lock() };
				if ( !target ) throw std::runtime_error { "Download session has ended" };

				const auto completion { std::make_shared< FollowState >( target->m_changed ) };
				SessionEntry child {
					.url = std::move( url ), .tags = std::move( tags ), .completion = completion, .parent_id = parent_id
				};
				if ( target->m_persistence )
				{
					const bool track_parent { parent->tryBeginWork() };
					auto release { folly::makeGuard(
						[ &parent, track_parent ]
						{
							if ( track_parent ) parent->endWork();
						} ) };
					js::requireJS( runtime->schedule(
						persistFollow( target, std::move( child ), track_parent ? parent : nullptr ) ) );
					release.dismiss();
				}
				else if ( !target->enqueue( std::move( child ) ) )
					completion->finish( "already_explored" );

				return completion;
			},
			.completion = entry.completion,
			.tags = entry.tags
		};
		const auto request_url { parseHttpUrl( entry.url ) };
		bool discovered { entry.parser_discovered };
		if ( !discovered && !entry.origin.empty() )
		{
			const auto selected { parseHttpUrl( entry.origin ) };
			discovered = selected.get_hostname() == request_url.get_hostname()
			          && selected.get_origin() != request_url.get_origin();
		}
		const auto match { owner->matchUrl( request_url, entry.parser, entry.url_class, discovered ) };
		if ( match )
			spdlog::debug(
				"Download {} matched parser {} URL class {}",
				entry.id,
				match->match.identity.parser,
				match->match.url_class );
		else
			spdlog::debug( "Download {} matched no URL class", entry.id );

		const auto normalized { parseHttpUrl( match ? match->match.identity.normalized : entry.normalized_url ) };
		if ( !entry.parser.empty() )
		{
			const bool available {
				match && match->match.identity.parser == entry.parser && match->match.url_class == entry.url_class
			};
			if ( !available )
			{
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

	folly::coro::Task<> finish( const SessionEntry& entry, const std::string status, std::string error = {} ) const
	{
		if ( session->m_persistence )
		{
			co_await session->m_persistence->finish( entry.id, status, error );
			entry.completion->finish( status, error );
		}
		else
			session->finish( entry, status, error );
	}

	folly::coro::Task<> processEntry( SessionEntry& entry )
	{
		if ( session->m_persistence )
		{
			const bool claimed { co_await session->m_persistence->claim( entry.id ) };
			if ( !claimed )
			{
				entry.completion->finish( "failed", "Download URL is no longer queued" );
				co_return;
			}
		}

		const auto result { co_await folly::coro::co_awaitTry( invoke( entry ) ) };
		const auto work_error { co_await entry.completion->waitForWork() };
		const bool cooldown {
			result.hasException()
			&& ( *request_deferred || result.exception().is_compatible_with< network::RequestDeferred >() )
		};

		if ( entry.deferred || cooldown )
		{
			const auto* error { entry.deferred ? "Saved parser or URL class is unavailable" :
			                                     "Host cooldown deferred the download until restart" };
			if ( session->m_persistence ) co_await session->m_persistence->finish( entry.id, "deferred", error );

			entry.completion->finish( entry.deferred ? "unsupported" : "failed", error );
			if ( !session->m_persistence ) session->retainDeferred( std::move( entry ), error );

			co_return;
		}

		if ( result.hasException() )
		{
			const auto error { result.exception().what() };
			co_await finish( entry, "failed", std::string { error.data(), error.size() } );
			spdlog::error( "Downloader parser failed: {}", error.c_str() );
			co_return;
		}

		if ( !work_error.empty() )
		{
			co_await finish( entry, "failed", work_error );
			spdlog::error( "Downloader follow could not be saved: {}", work_error );
			co_return;
		}

		co_await finish( entry, result.value() ? "completed" : "unsupported" );
	}

	folly::coro::Task<> process( SessionEntry entry )
	{
		const auto finished { folly::makeGuard(
			[ this, id = entry.id ]
			{
				{
					const std::lock_guard lock { session->m_mutex };
					session->m_running.erase( id );
				}

				--active;
				session->m_changed->post();
			} ) };

		try
		{
			const auto started { std::chrono::steady_clock::now() };
			if ( spdlog::should_log( spdlog::level::debug ) )
				spdlog::debug( "Download {} started: {}", entry.id, logSafeUrl( parseHttpUrl( entry.url ) ) );

			co_await processEntry( entry );
			spdlog::debug( "Download {} finished in {} ms", entry.id, millisecondsSince( started ) );
		}
		catch ( const std::exception& error )
		{
			entry.completion->finish( "failed", error.what() );
			spdlog::error( "Downloader URL {} could not update its state: {}", entry.id, error.what() );
		}
	}

	[[nodiscard]] bool hasPendingParserWork() const
	{
		return std::ranges::any_of(
			parsers | std::views::values, []( const Parser& parser ) { return parser.runtime->hasPendingWork(); } );
	}

	static folly::coro::Task<> run( const std::shared_ptr< SessionRun > execution, const bool keep_open )
	{
		auto& queue { *execution->session };
		folly::coro::AsyncScope work;
		while ( true )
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

			const bool stopping { !keep_open || queue.m_stopping.load() };
			if ( stopping && execution->active == 0 && !execution->hasPendingParserWork() ) break;

			co_await *queue.m_changed;
		}

		co_await work.joinAsync();
		for ( auto& [ runtime, dispatcher ] : execution->parsers | std::views::values )
		{
			co_await runtime->shutdown();
			runtime->enter();
			dispatcher.reset();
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

folly::coro::Task<> Downloader::runSession(
	std::shared_ptr< Session > session,
	std::shared_ptr< ParserHost > host,
	const UnmatchedURL unmatched,
	const bool keep_open ) const
{
	if ( !session || !host ) throw std::invalid_argument { "Downloader requires a session and parser host" };

	auto execution { std::make_shared< SessionRun >( m_state, std::move( session ), std::move( host ), unmatched ) };
	return runScheduledSession( m_state->executors.js, SessionRun::run( std::move( execution ), keep_open ) );
}

URLIdentity Downloader::identify( const std::string_view url ) const
{
	const auto parsed { parseHttpUrl( url ) };
	auto match { m_state->matchUrl( parsed ) };
	if ( match ) return std::move( match->match.identity );

	const auto normalized { normalizeQuery( parsed, true ) };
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
