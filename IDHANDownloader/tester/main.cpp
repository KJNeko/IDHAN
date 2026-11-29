#include <folly/ScopeGuard.h>
#include <folly/Singleton.h>
#include <folly/coro/AsyncScope.h>
#include <folly/coro/Baton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <json/json.h>
#include <spdlog/spdlog.h>

#include <ada.h>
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
#include <utility>

#include "idhan/SHA256Hasher.hpp"
#include "idhan/downloader/Downloader.hpp"
#include "idhan/downloader/bindings/fetch/ReadableStream.hpp"
#include "idhan/downloader/session/ParserHost.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::downloader::tester
{

using namespace idhan::js;
using Clock = std::chrono::steady_clock;

struct KeyValue
{
	std::string json;
	std::chrono::seconds lifetime;
	Clock::time_point expires;
};

struct Run
{
	std::deque< std::string > urls {};
	std::mutex queue_mutex {};
	std::set< std::string > seen {};
	Json::Value secrets {};
	Json::Value parser_options { Json::objectValue };
	std::map< std::pair< std::string, std::string >, KeyValue > kv {};
	std::mutex import_mutex {};
	std::set< SHA256 > hashes {};
	std::atomic_bool failed {};
	std::size_t imports {};
	std::size_t jobs { 4 };
	std::size_t running {};
	folly::coro::Baton changed {};

	ImportOutcome report( SHA256 hash, std::size_t bytes, const std::string& filename )
	{
		const std::scoped_lock lock { import_mutex };
		const bool inserted { hashes.insert( hash ).second };
		++imports;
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

class TesterHost final : public ParserHost
{
	std::shared_ptr< Run > m_run;

  public:

	explicit TesterHost( std::shared_ptr< Run > run ) noexcept : m_run( std::move( run ) ) {}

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

	folly::coro::Task<> follow( std::string url, Json::Value ) override
	{
		spdlog::info( "Queued follow {}", url );
		{
			const std::scoped_lock lock { m_run->queue_mutex };
			m_run->urls.push_back( std::move( url ) );
		}
		m_run->changed.post();
		co_return;
	}

	folly::coro::Task<> learnHost( std::string parser, std::string origin, std::string url_class ) override
	{
		spdlog::info( "{} discovered {} at {}", parser, url_class, origin );
		co_return;
	}

	Json::Value options( const std::string_view parser ) override
	{
		const auto& overrides { std::as_const( m_run->parser_options ) };
		const auto& selected { overrides[ std::string { parser } ] };
		if ( !selected.isObject() ) return Json::Value { Json::objectValue };

		return selected;
	}

	folly::coro::Task< UrlLookupState > lookupUrl( std::string ) override { co_return UrlLookupState {}; }

	[[nodiscard]] folly::coro::Task< ImportOutcome > importFile( ParserImport file ) override
	{
		return hashImport( m_run, std::move( file.stream ), std::move( file.filename ) );
	}
};

static folly::coro::Task<> processUrl(
	const Downloader& downloader,
	std::shared_ptr< Run > run,
	std::shared_ptr< TesterHost > host,
	std::string url )
{
	const auto finished { folly::makeGuard(
		[ run ]
		{
			--run->running;
			run->changed.post();
		} ) };
	try
	{
		co_await downloader.run( url, std::move( host ), UnmatchedURL::import_directly );
	}
	catch ( const std::exception& error )
	{
		spdlog::error( "Parser run failed for {} ({})", url, error.what() );
		run->failed = true;
	}
}

static void launch(
	folly::coro::AsyncScope& scope,
	const JSExecutors& executors,
	const Downloader& downloader,
	const std::shared_ptr< Run >& run,
	const std::shared_ptr< TesterHost >& host )
{
	while ( run->running < run->jobs )
	{
		std::string url;
		{
			const std::scoped_lock lock { run->queue_mutex };
			if ( run->urls.empty() ) return;

			url = std::move( run->urls.front() );
			run->urls.pop_front();
		}
		if ( !run->seen.insert( url ).second ) continue;

		++run->running;
		scope.add(
			folly::coro::co_withExecutor( executors.js, processUrl( downloader, run, host, std::move( url ) ) ) );
	}
}

static folly::coro::Task< int > process(
	JSExecutors executors,
	const Downloader& downloader,
	std::shared_ptr< Run > run )
{
	const auto host { std::make_shared< TesterHost >( run ) };
	folly::coro::AsyncScope scope {};
	for ( ;; )
	{
		run->changed.reset();
		launch( scope, executors, downloader, run, host );
		if ( run->running == 0 ) break;

		co_await run->changed;
	}

	co_await scope.joinAsync();
	spdlog::info( "Processed {} URL(s) and hashed {} import(s)", run->seen.size(), run->imports );
	co_return run->failed ? EXIT_FAILURE : EXIT_SUCCESS;
}

static void usage( std::ostream& output )
{
	output << "Usage: IDHANDownloaderScriptTester [--parser-dir PATH] [--secrets FILE] "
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

static int runMain( int argc, char** argv )
{
	auto run { std::make_shared< Run >() };
	std::filesystem::path parser_dir { IDHAN_DOWNLOADER_PARSER_DIR };
	std::filesystem::path secrets;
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

		if ( argument == "--option" )
		{
			if ( ++index == argc ) throw std::invalid_argument { "Expected --option PARSER.NAME=JSON" };

			addParserOption( run->parser_options, argv[ index ] );
			continue;
		}

		if ( argument.starts_with( '-' ) )
			throw std::invalid_argument { "Unknown argument " + std::string { argument } };

		run->urls.emplace_back( parseHttpUrl( argument ).get_href() );
	}

	if ( run->urls.empty() )
	{
		usage( std::cerr );
		return EXIT_FAILURE;
	}

	run->secrets = readSecrets( secrets.empty() ? defaultSecretsPath( argv[ 0 ] ) : secrets );

	folly::SingletonVault::singleton()->registrationComplete();
	IOUring::init();
	folly::CPUThreadPoolExecutor pool { 4 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const auto js { folly::SerialExecutor::create( work ) };
	const JSExecutors executors { js, work };
	const Downloader downloader { std::move( parser_dir ), executors };
	return folly::coro::blockingWait( folly::coro::co_withExecutor( js, process( executors, downloader, run ) ) );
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
