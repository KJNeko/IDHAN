#include <folly/ScopeGuard.h>
#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <json/json.h>
#include <spdlog/cfg/env.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <ada.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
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
#include <vector>

#include "idhan/SHA256Hasher.hpp"
#include "idhan/downloader/Downloader.hpp"
#include "idhan/downloader/HttpUrl.hpp"
#include "idhan/downloader/RedactingLogger.hpp"
#include "idhan/downloader/Session.hpp"
#include "idhan/downloader/URLHostname.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/downloader/session/ParserHost.hpp"
#include "idhan/formatBytes.hpp"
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
	std::set< std::string > seen {};
	std::mutex seen_mutex {};
	Json::Value secrets { Json::objectValue };
	Json::Value parser_options { Json::objectValue };
	std::map< std::pair< std::string, std::string >, KeyValue > kv {};
	std::mutex import_mutex {};
	std::set< SHA256 > hashes {};
	std::atomic_bool failed {};
	std::size_t imports {};

	ImportOutcome report( SHA256 hash, std::size_t bytes, const std::string& filename )
	{
		const std::scoped_lock lock { import_mutex };
		const bool inserted { hashes.insert( hash ).second };
		++imports;
		spdlog::info( "SHA-256 {}  {}  {}", hash.hex(), formatBytes( bytes ), filename );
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

		spdlog::debug( "Hashing import {}", filename );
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

static folly::coro::Task<> finishUrl( std::shared_ptr< Run > run, folly::Try< bool > result )
{
	if ( result.hasException() )
	{
		run->failed = true;
		spdlog::error( "URL processing failed: {}", result.exception().what() );
	}

	co_return;
}

class TesterHost final : public ParserHost, public std::enable_shared_from_this< TesterHost >
{
	std::shared_ptr< Run > m_run;
	Downloader m_downloader;
	std::weak_ptr< Session > m_session;

  public:

	TesterHost( std::shared_ptr< Run > run, Downloader downloader, const std::shared_ptr< Session >& session ) :
	  m_run( std::move( run ) ),
	  m_downloader( std::move( downloader ) ),
	  m_session( session )
	{}

	folly::coro::Task<> enqueue( std::string url, const Session::Source source = Session::Source::root )
	{
		auto session { m_session.lock() };
		if ( !session ) throw std::runtime_error { "The tester session is unavailable" };

		auto identity { m_downloader.identify( url ) };
		{
			const std::lock_guard lock { m_run->seen_mutex };
			const bool inserted { m_run->seen.insert( std::move( identity.canonical_url ) ).second };
			if ( !inserted ) co_return;
		}

		co_await session->enqueue(
			std::move( url ),
			shared_from_this(),
			[ run = m_run ]( folly::Try< bool > result ) { return finishUrl( run, std::move( result ) ); },
			source );
	}

	[[nodiscard]] std::string userAgent() const override { return std::string { user_agent }; }

	[[nodiscard]] folly::coro::Task< Json::Value > secrets( std::string hostname ) override
	{
		const auto& secrets { std::as_const( m_run->secrets ) };
		std::string host { normalizeHostname( hostname ) };
		while ( !secrets.isMember( host ) )
		{
			const auto dot { host.find( '.' ) };
			if ( dot == std::string::npos ) co_return Json::Value { Json::objectValue };

			host.erase( 0, dot + 1 );
		}

		co_return secrets[ host ];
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
		return enqueue( std::move( url ), Session::Source::follow );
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
		return hashImport( m_run, file.blob->stream(), std::move( file.filename ) );
	}
};

static folly::coro::Task< int > process(
	const Downloader& downloader,
	std::shared_ptr< Run > run,
	std::vector< std::string > urls )
{
	const auto session { std::make_shared< Session >( downloader, UnmatchedURL::import_directly ) };
	const auto host { std::make_shared< TesterHost >( run, downloader, session ) };
	for ( auto& url : urls )
	{
		try
		{
			co_await host->enqueue( std::move( url ) );
		}
		catch ( const std::exception& error )
		{
			run->failed = true;
			spdlog::error( "URL processing failed: {}", error.what() );
		}
	}

	co_await session->drain();
	spdlog::info( "Processed {} URL(s) and hashed {} import(s)", run->seen.size(), run->imports );
	co_return run->failed ? EXIT_FAILURE : EXIT_SUCCESS;
}

static void usage( std::ostream& output )
{
	output << "Usage: IDHANDownloaderScriptTester [--parser-dir PATH] [--secrets FILE] "
			  "[--option PARSER.NAME=JSON]... URL...\n";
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

static Json::Value readSecrets( const std::filesystem::path& path )
{
	std::ifstream input { path };
	if ( !input ) throw std::runtime_error { "Cannot open parser secrets file " + path.string() };

	Json::CharReaderBuilder builder;
	Json::CharReaderBuilder::strictMode( &builder.settings_ );
	Json::Value secrets;
	if ( !Json::parseFromStream( builder, input, &secrets, nullptr ) || !secrets.isObject() )
		throw std::invalid_argument { "Expected a JSON object keyed by hostname in the parser secrets file" };

	for ( const auto& credentials : secrets )
	{
		if ( !credentials.isObject() )
			throw std::invalid_argument { "Expected a secret object for each hostname in the parser secrets file" };
	}

	return secrets;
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

static int runMain( int argc, char** argv )
{
	spdlog::set_default_logger(
		std::make_shared< idhan::downloader::RedactingLogger >(
			"", std::make_shared< spdlog::sinks::stdout_color_sink_mt >() ) );
	spdlog::set_level( spdlog::level::debug );
	spdlog::cfg::load_env_levels();
	auto run { std::make_shared< Run >() };
	std::vector< std::string > urls;
	std::filesystem::path parser_dir { IDHAN_DOWNLOADER_PARSER_DIR };
	std::optional< std::filesystem::path > secrets_path;
	for ( int index { 1 }; index < argc; ++index )
	{
		const std::string_view argument { argv[ index ] };
		if ( argument == "--help" )
		{
			usage( std::cout );
			return EXIT_SUCCESS;
		}

		if ( argument == "--parser-dir" )
		{
			if ( ++index == argc ) throw std::invalid_argument { "Expected a path after " + std::string { argument } };

			parser_dir = argv[ index ];
			continue;
		}

		if ( argument == "--secrets" )
		{
			if ( ++index == argc ) throw std::invalid_argument { "Expected a path after --secrets" };

			secrets_path.emplace( argv[ index ] );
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

		urls.emplace_back( parseHttpUrl( argument ).get_href() );
	}

	if ( urls.empty() )
	{
		usage( std::cerr );
		return EXIT_FAILURE;
	}

	if ( !secrets_path )
	{
		auto staged { defaultSecretsPath( argv[ 0 ] ) };
		if ( std::filesystem::exists( staged ) ) secrets_path = std::move( staged );
	}

	if ( secrets_path )
	{
		spdlog::info( "Using parser secrets from {}", secrets_path->string() );
		run->secrets = readSecrets( *secrets_path );
	}

	folly::SingletonVault::singleton()->registrationComplete();
	IOUring::init();
	folly::CPUThreadPoolExecutor pool { 4 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const auto js { folly::SerialExecutor::create( work ) };
	const JSExecutors executors { js, work };
	const Downloader downloader { std::move( parser_dir ), executors };
	return folly::coro::blockingWait(
		folly::coro::co_withExecutor( js, process( downloader, run, std::move( urls ) ) ) );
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
		spdlog::critical( "{}", error.what() );
		return EXIT_FAILURE;
	}
}
