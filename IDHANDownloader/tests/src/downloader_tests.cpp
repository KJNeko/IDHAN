#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <utility>
#include <vector>

#include "idhan/downloader/Downloader.hpp"
#include "idhan/downloader/Session.hpp"
#include "idhan/downloader/session/ParserHost.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::downloader::tests
{

class RecordingHost final : public ParserHost
{
  public:

	std::string looked_up;
	std::vector< std::string > followed;
	Json::Value follow_tags;
	std::string reused_url;
	bool reuse_import {};
	std::size_t learned_hosts {};

	std::string userAgent() const override { return "IDHANDownloaderTests"; }

	folly::coro::Task< Json::Value > secrets( std::string ) override { co_return Json::Value { Json::objectValue }; }

	std::optional< std::string > loadValue( const std::string&, const std::string& ) override { return std::nullopt; }

	void storeValue( const std::string&, const std::string&, std::string, std::chrono::seconds ) override {}

	bool eraseValue( const std::string&, const std::string& ) override { return false; }

	Json::Value options( std::string_view parser ) override
	{
		Json::Value result { Json::objectValue };
		result[ "parser" ] = std::string { parser };
		return result;
	}

	folly::coro::Task< bool > reuseUrlImport( const std::string& url, const Json::Value& ) override
	{
		reused_url = url;
		co_return reuse_import;
	}

	folly::coro::Task<> follow( std::string url, Json::Value tags ) override
	{
		followed.push_back( std::move( url ) );
		follow_tags = std::move( tags );
		co_return;
	}

	folly::coro::Task<> learnHost( std::string parser, std::string origin, std::string url_class ) override
	{
		EXPECT_EQ( parser, "fixture" );
		EXPECT_EQ( origin, "https://learned.test" );
		EXPECT_EQ( url_class, "fixture" );
		++learned_hosts;
		co_return;
	}

	folly::coro::Task< js::UrlLookupState > lookupUrl( std::string url ) override
	{
		looked_up = std::move( url );
		co_return js::UrlLookupState { .type = js::UrlKind::post, .seen = true };
	}

	folly::coro::Task< ImportOutcome > importFile( ParserImport file ) override
	{
		if ( file.filename == "post.bin" ) co_return ImportOutcome { .record_id = 101 };

		throw std::runtime_error { "Unexpected import" };
	}
};

class ParserDirectory
{
	std::filesystem::path m_path;

  public:

	ParserDirectory()
	{
		auto pattern { ( std::filesystem::temp_directory_path() / "idhan-downloader-XXXXXX" ).string() };
		const auto* path { mkdtemp( pattern.data() ) };
		if ( !path ) throw std::runtime_error { "Could not create parser test directory" };

		m_path = path;
	}

	~ParserDirectory()
	{
		std::error_code error;
		std::filesystem::remove_all( m_path, error );
	}

	const std::filesystem::path& path() const { return m_path; }
};

TEST( Downloader, RunsGeneratorResolvedByQualifiedKey )
{
	folly::SingletonVault::singleton()->registrationComplete();
	const ParserDirectory parsers;
	{
		std::ofstream module { parsers.path() / "fixture.mjs" };
		module << R"js(
export const urlClasses = [{id: "fixture", version: 1, hosts: ["fixture.test"], parser: "fixture",
    url_patterns: [{name: "Search", generator: "search", patterns: [{pathname: "/search"}]}]}];
export default class Fixture {
    static metadata = {formatVersion: 1, sdkVersion: "test", id: "fixture", version: 1, options: [], discoveries: [],
        handlers: [{id: "search", method: "search", parameters: {}}]};
    async search(input, session) {
        await session.queueFollow(input.domain + "/result");
    }
}
)js";
		ASSERT_TRUE( module );
	}

	folly::CPUThreadPoolExecutor pool { 2 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const Downloader downloader { parsers.path(), js::JSExecutors { folly::SerialExecutor::create( work ), work } };
	auto invocation { downloader.resolveGenerator( "fixture:search", {} ) };

	const auto host { std::make_shared< RecordingHost >() };
	Session session { downloader };
	bool completed {};
	folly::coro::blockingWait( session.enqueue(
		std::move( invocation ),
		host,
		[ &completed ]( folly::Try< bool > result ) -> folly::coro::Task<>
		{
			completed = result.value();
			co_return;
		} ) );
	folly::coro::blockingWait( session.drain() );
	EXPECT_TRUE( completed );
	EXPECT_EQ( host->followed, ( std::vector< std::string > { "https://fixture.test/result" } ) );
}

TEST( Downloader, ReusesKnownUrlBeforeDownloading )
{
	const auto host { std::make_shared< RecordingHost >() };
	host->reuse_import = true;
	UrlImport job { .request = { .url = "https://fixture.test/file.png" }, .filename = "file.png", .metadata = {} };
	folly::coro::blockingWait( importUrl( nullptr, host, std::move( job ), {} ) );
	EXPECT_EQ( host->reused_url, "https://fixture.test/file.png" );
}

TEST( Downloader, RunsRegisteredModuleAndAwaitsHostCallbacks )
{
	folly::SingletonVault::singleton()->registrationComplete();
	IOUring::init();
	const ParserDirectory parsers;
	{
		std::ofstream classes { parsers.path() / "classes.mjs" };
		classes << R"js(
export const urlClasses = [
	{
		id: "fixture", version: 1, hosts: ["fixture.test"], parser: "fixture",
		requestRate: {requests: 3, seconds: 7},
		url_patterns: [
			{name: "Post", generator: "post", patterns: [{pathname: "/post"}]},
			{name: "Missing generator", generator: "missing", patterns: [{pathname: "/missing"}]},
			{name: "No generator", patterns: [{pathname: "/no-generator"}]}
		]
	},
	{
		id: "orphan", version: 1, hosts: ["orphan.test"], parser: "absent",
		url_patterns: [{name: "Post", generator: "post", patterns: [{pathname: "/post"}]}]
	}
];
)js";
		ASSERT_TRUE( classes );
	}
	{
		std::ofstream module { parsers.path() / "test.mjs" };
		module << R"js(
async function importRecord(session, filename) {
	const file = await idhan.createFile();
	await file.writable.write(new Uint8Array([1]));
	await session.import(file, {filename});
}

export default class Fixture {
	static metadata = {
		formatVersion: 1, sdkVersion: "test", id: "fixture", version: 1,
		options: [], discoveries: [{method: "discover", urlClass: "fixture"}],
		handlers: [{id: "post", method: "post", parameters: {}}]
	};

	discover(input) {
		const candidate = new URL(input.url);
		return candidate.hostname === "learned.test" ? {origin: candidate.origin} : null;
	}

	async post(input, session) {
		const state = await idhan.fetchUrlState(input.url);
		if (!state.seen || state.type !== "post" || session.options.parser !== "fixture") {
			throw new Error("Unexpected host state");
		}
		await importRecord(session, "post.bin");
		const urlSubmission = await session.queueFollow("/first");
		const taggedSubmission = await session.queueFollow({url: "/next", tags: {fixture: ["queued"]}});
		if (urlSubmission !== undefined || taggedSubmission !== undefined) {
			throw new Error("Expected queueFollow to resolve without a result");
		}
	}
}
)js";
		ASSERT_TRUE( module );
	}

	folly::CPUThreadPoolExecutor pool { 2 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const auto js_executor { folly::SerialExecutor::create( work ) };
	const Downloader downloader { parsers.path(), js::JSExecutors { js_executor, work } };
	const auto host { std::make_shared< RecordingHost >() };

	EXPECT_FALSE( folly::coro::blockingWait( downloader.run( "https://fixture.test/unmatched", host ) ) );
	EXPECT_TRUE( folly::coro::blockingWait( downloader.run( "https://fixture.test/post", host ) ) );
	EXPECT_EQ( host->looked_up, "https://fixture.test/post" );
	EXPECT_EQ(
		host->followed, ( std::vector< std::string > { "https://fixture.test/first", "https://fixture.test/next" } ) );
	ASSERT_TRUE( host->follow_tags[ "fixture" ].isArray() );
	ASSERT_EQ( host->follow_tags[ "fixture" ].size(), 1u );
	EXPECT_EQ( host->follow_tags[ "fixture" ][ 0u ].asString(), "queued" );
	EXPECT_FALSE( folly::coro::blockingWait( downloader.run( "https://orphan.test/post", host ) ) );
	EXPECT_FALSE( folly::coro::blockingWait( downloader.run( "https://fixture.test/missing", host ) ) );
	EXPECT_FALSE( folly::coro::blockingWait( downloader.run( "https://fixture.test/no-generator", host ) ) );

	EXPECT_TRUE( folly::coro::blockingWait( downloader.run( "https://learned.test/post", host ) ) );
	EXPECT_EQ( downloader.identify( "https://learned.test/post" ).url_class, "fixture" );
	EXPECT_TRUE( folly::coro::blockingWait( downloader.run( "https://learned.test/post", host ) ) );
	EXPECT_EQ( host->learned_hosts, 1u );
	EXPECT_TRUE( downloader.identify( "https://learned.test:8443/post" ).url_class.empty() );

	ParserRegistry registry { parsers.path() };
	auto origin { ada::parse< ada::url_aggregator >( "https://learned.test" ) };
	ASSERT_TRUE( origin.has_value() );
	const auto lanes { registry.learnHost( "fixture", *origin, "fixture" ) };
	ASSERT_TRUE( lanes.has_value() );
	const auto policy { lanes->resolve( "learned.test" ).policy };
	ASSERT_TRUE( policy.rate.has_value() );
	EXPECT_EQ( policy.rate->requests, 3 );
	EXPECT_EQ( policy.rate->window, std::chrono::seconds { 7 } );
}

} // namespace idhan::downloader::tests
