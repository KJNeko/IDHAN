#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <utility>

#include "idhan/downloader/Downloader.hpp"
#include "idhan/downloader/Session.hpp"
#include "idhan/downloader/session/ParserHost.hpp"

namespace idhan::downloader::tests
{

class RecordingHost final : public ParserHost
{
  public:

	std::string looked_up;
	std::string followed;
	Json::Value follow_tags;
	std::weak_ptr< Session > stop_on_lookup;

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

	folly::coro::Task<> follow( std::string url, Json::Value tags ) override
	{
		followed = std::move( url );
		follow_tags = std::move( tags );
		co_return;
	}

	folly::coro::Task<> learnHost( std::string, std::string, std::string ) override { co_return; }

	folly::coro::Task< js::UrlLookupState > lookupUrl( std::string url ) override
	{
		looked_up = std::move( url );
		if ( const auto session = stop_on_lookup.lock() ) session->requestStop();
		co_return js::UrlLookupState { .type = js::UrlKind::post, .seen = true };
	}

	folly::coro::Task< ImportOutcome > importFile( ParserImport ) override
	{
		throw std::runtime_error { "Unexpected import" };
		co_return ImportOutcome {};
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

TEST( Downloader, RunsRegisteredModuleAndAwaitsHostCallbacks )
{
	folly::SingletonVault::singleton()->registrationComplete();
	const ParserDirectory parsers;
	{
		std::ofstream module { parsers.path() / "test.mjs" };
		module << R"js(
export default class Fixture {
	static metadata = {
		formatVersion: 1, sdkVersion: "test", id: "fixture", version: 1,
		options: [], discoveries: [],
		handlers: [{id: "post", method: "post", parameters: {}}],
		urlClasses: [{
			id: "fixture", version: 1, hosts: ["fixture.test"],
			url_patterns: [{name: "Post", generator: "post", patterns: [
				{pathname: "/post"}, {pathname: "/parent"}, {pathname: "/child"},
				{pathname: "/detached"}, {pathname: "/detached-child"}
			]}],
			generators: [{id: "post", handler: "post", name: "Post", params: {}}]
		}]
	};

	async post(input, session) {
		if (input.url.endsWith("/detached")) {
			await idhan.fetchUrlState(input.url);
			const child = session.queueFollow("/detached-child");
			void session.delay(20).then(async () => {
				const result = await child;
				if (result.status !== "completed") return;
				await idhan.fetchUrlState("https://fixture.test/detached-finished");
			});
			return;
		}
		if (input.url.endsWith("/detached-child")) return;

		if (input.url.endsWith("/child")) {
			if (!this.parentWaiting) throw new Error("Child got a different parser instance");
			const duplicate = await session.queueFollow("/parent");
			if (duplicate.status !== "already_explored") throw new Error("Unexpected duplicate status");
			return;
		}
		if (input.url.endsWith("/parent")) {
			this.parentWaiting = true;
			await idhan.fetchUrlState(input.url);
			session.queueFollow({url: "/later", tags: {fixture: ["saved"]}});
			const child = await session.queueFollow("/child");
			if (child.status !== "completed") throw new Error("Child did not complete");
			return;
		}
		const state = await idhan.fetchUrlState(input.url);
		if (!state.seen || state.type !== "post" || session.options.parser !== "fixture") {
			throw new Error("Unexpected host state");
		}
		await session.follow({url: "/next", tags: {fixture: ["queued"]}});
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

	Session session { downloader, { "https://fixture.test/post?token=first" } };
	EXPECT_FALSE( session.enqueue( { .url = "https://fixture.test/post?token=second", .tags = {} } ) );
	const auto entry { session.claim() };
	ASSERT_TRUE( entry );
	EXPECT_EQ( entry->url, "https://fixture.test/post?token=first" );
	EXPECT_FALSE( session.claim() );

	EXPECT_FALSE( folly::coro::blockingWait( downloader.run( "https://fixture.test/unmatched", host ) ) );
	EXPECT_TRUE( folly::coro::blockingWait( downloader.run( "https://fixture.test/post", host ) ) );
	EXPECT_EQ( host->looked_up, "https://fixture.test/post" );
	EXPECT_EQ( host->followed, "https://fixture.test/next" );
	ASSERT_TRUE( host->follow_tags[ "fixture" ].isArray() );
	ASSERT_EQ( host->follow_tags[ "fixture" ].size(), 1u );
	EXPECT_EQ( host->follow_tags[ "fixture" ][ 0u ].asString(), "queued" );
	auto draining {
		std::make_shared< Session >( downloader, std::vector< std::string > { "https://fixture.test/parent" } )
	};
	host->stop_on_lookup = draining;
	folly::coro::blockingWait( downloader.runSession( draining, host ) );
	EXPECT_FALSE( draining->failed() );
	const auto snapshot { draining->snapshot() };
	ASSERT_EQ( snapshot[ "pending" ].size(), 1u );
	const auto restored { Session::restore( downloader, snapshot ) };
	const auto pending { restored->claim() };
	ASSERT_TRUE( pending );
	EXPECT_EQ( pending->url, "https://fixture.test/later" );
	EXPECT_EQ( pending->tags[ "fixture" ][ 0u ].asString(), "saved" );
	EXPECT_FALSE( restored->enqueue( { .url = "https://fixture.test/parent", .tags = {} } ) );

	auto detached {
		std::make_shared< Session >( downloader, std::vector< std::string > { "https://fixture.test/detached" } )
	};
	host->stop_on_lookup = detached;
	folly::coro::blockingWait( downloader.runSession( detached, host ) );
	EXPECT_FALSE( detached->hasPending() );
	EXPECT_EQ( host->looked_up, "https://fixture.test/detached-finished" );
}

} // namespace idhan::downloader::tests
