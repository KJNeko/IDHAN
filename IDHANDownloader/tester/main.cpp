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
#include "idhan/downloader/bindings/fetch/ReadableStream.hpp"
#include "idhan/downloader/session/ParserDispatcher.hpp"
#include "idhan/downloader/session/ParserHost.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"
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

static constexpr std::string_view user_agent { "IDHANDownloaderScriptTester/1.0" };

static folly::coro::Task< ImportOutcome > hashImport(
	std::shared_ptr< Run > run,
	std::shared_ptr< fetch::ReadableStream > stream,
	std::string filename )
{
	try
	{
		auto source { stream->consume() };
		if ( !source ) throw std::runtime_error { "The import body is unavailable" };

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
	auto stream { co_await openStream( std::move( request ), std::string { user_agent } ) };
	co_await hashImport( std::move( run ), std::move( stream ), std::move( filename ) );
}

class TesterHost final : public ParserHost
{
	std::shared_ptr< Run > m_run;

  public:

	explicit TesterHost( std::shared_ptr< Run > run ) : m_run( std::move( run ) ) {}

	[[nodiscard]] std::string userAgent() const override { return std::string { user_agent }; }

	[[nodiscard]] Json::Value secrets( const std::string_view hostname ) override
	{
		std::string host { hostname };
		while ( !m_run->secrets.isMember( host ) )
		{
			const auto dot { host.find( '.' ) };
			if ( dot == std::string::npos ) return Json::Value { Json::objectValue };

			host.erase( 0, dot + 1 );
		}

		return m_run->secrets[ host ];
	}

	[[nodiscard]] std::optional< std::string > loadValue( const std::string& parser, const std::string& key ) override
	{
		const auto now { Clock::now() };
		const auto entry { m_run->kv.find( { parser, key } ) };
		if ( entry == m_run->kv.end() ) return std::nullopt;

		auto& stored { entry->second };
		if ( stored.expires <= now )
		{
			m_run->kv.erase( entry );
			return std::nullopt;
		}

		stored.expires = now + stored.lifetime;
		return stored.json;
	}

	void storeValue(
		const std::string& parser,
		const std::string& key,
		std::string json,
		const std::chrono::seconds lifetime ) override
	{
		m_run->kv.insert_or_assign(
			{ parser, key }, KeyValue { std::move( json ), lifetime, Clock::now() + lifetime } );
	}

	bool eraseValue( const std::string& parser, const std::string& key ) override
	{
		const auto entry { m_run->kv.find( { parser, key } ) };
		if ( entry == m_run->kv.end() ) return false;

		const bool live { entry->second.expires > Clock::now() };
		m_run->kv.erase( entry );
		return live;
	}

	void follow( std::string url, Json::Value ) override
	{
		spdlog::info( "Queued follow {}", url );
		m_run->urls.push_back( std::move( url ) );
		m_run->changed.post();
	}

	void learnHost( const std::string& origin, const std::string& url_class ) override
	{
		spdlog::info( "Discovered {} at {}", url_class, origin );
	}

	[[nodiscard]] folly::coro::Task< ImportOutcome > importFile( ParserImport file ) override
	{
		return hashImport( m_run, std::move( file.stream ), std::move( file.filename ) );
	}
};

static Json::Value parserOptions( const Run& run, const std::string& parser )
{
	const auto& selected { run.parser_options[ parser ] };
	if ( !selected.isObject() ) return Json::Value { Json::objectValue };

	return selected;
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
	if ( !parser->hasManifest() )
	{
		if ( !match ) co_return false;

		spdlog::info( "Matched URL class {}", match->url_class );
		run->status->stage( status_run, Stage::running, "unnamed", match->url_class );
		if ( !match->pattern.empty() ) throw std::runtime_error { "URL class has no executable parser" };

		run->status->stage( status_run, Stage::downloading );
		co_await download( run, { .url = std::string { url.get_href() } }, std::string { url.get_pathname() } );
		co_return true;
	}

	ParserDispatcher dispatcher { parser, std::make_shared< TesterHost >( run ) };
	const auto parser_name { dispatcher.manifest().m_id };
	auto options { parserOptions( *run, parser_name ) };
	ParserInvocation invocation { .url = url, .domain = parseUrl( url.get_origin() ), .options = options };
	if ( match )
	{
		spdlog::info( "Matched URL class {}", match->url_class );
		run->status->stage( status_run, Stage::running, parser_name, match->url_class );
		invocation.url_class = match->url_class;
	}
	else
	{
		if ( dispatcher.manifest().m_discoveries.empty() ) co_return false;

		run->status->stage( status_run, Stage::probing, parser_name );
		auto result { co_await folly::coro::co_awaitTry( dispatcher.discover( url, std::move( options ) ) ) };
		if ( result.hasException() )
		{
			spdlog::debug( "Discovery probe failed ({})", result.exception().what() );
			co_return false;
		}

		const auto& discovered { result.value() };
		if ( !discovered ) co_return false;

		run->status->stage( status_run, Stage::running, {}, discovered->url_class );
		invocation.domain = parseUrl( discovered->origin );
		invocation.url_class = discovered->url_class;
	}

	co_await dispatcher.run( std::move( invocation ) );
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
