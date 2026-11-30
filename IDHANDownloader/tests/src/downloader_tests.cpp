#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "idhan/downloader/Downloader.hpp"
#include "idhan/downloader/Session.hpp"
#include "idhan/downloader/session/FollowState.hpp"
#include "idhan/downloader/session/ParserHost.hpp"
#include "idhan/downloader/session/SessionPersistence.hpp"
#include "idhan/io/IOUring.hpp"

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

	folly::coro::Task< ImportOutcome > importFile( ParserImport file ) override
	{
		if ( file.filename == "parent-first.bin" ) co_return ImportOutcome { .record_id = 101 };

		if ( file.filename == "parent-second.bin" ) co_return ImportOutcome { .existing = true, .record_id = 102 };

		if ( file.filename == "child.bin" ) co_return ImportOutcome { .record_id = 201 };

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

class RecordingSessionPersistence final : public SessionPersistence
{
	std::mutex m_mutex;

  public:

	std::map< DownloadSessionUrlID, SessionEntry > entries;
	std::map< DownloadSessionUrlID, std::string > states;
	std::map< DownloadSessionUrlID, std::vector< RecordID > > imports;

	folly::coro::Task< DownloadSessionUrlID > enqueue( const SessionEntry& entry ) override
	{
		const std::lock_guard lock { m_mutex };
		for ( const auto& [ id, saved ] : entries )
		{
			if ( saved.comparison_key == entry.comparison_key ) co_return 0;
		}

		const auto id { static_cast< DownloadSessionUrlID >( entries.size() + 1 ) };
		auto saved { entry };
		saved.completion.reset();
		entries.emplace( id, std::move( saved ) );
		states.emplace( id, "pending" );
		co_return id;
	}

	folly::coro::Task< bool > claim( const DownloadSessionUrlID id ) override
	{
		const std::lock_guard lock { m_mutex };
		EXPECT_EQ( states.at( id ), "pending" );
		states.at( id ) = "processing";
		co_return true;
	}

	folly::coro::Task<> finish( const DownloadSessionUrlID id, std::string status, std::string ) override
	{
		const std::lock_guard lock { m_mutex };
		EXPECT_EQ( states.at( id ), "processing" );
		states.at( id ) = std::move( status );
		co_return;
	}

	folly::coro::Task<> selectParser( DownloadSessionUrlID, std::string, std::string, std::string ) override
	{
		co_return;
	}

	folly::coro::Task<> recordImport( const DownloadSessionUrlID id, const ImportOutcome& outcome ) override
	{
		const std::lock_guard lock { m_mutex };
		EXPECT_EQ( states.at( id ), "processing" );
		if ( outcome.record_id ) imports[ id ].push_back( *outcome.record_id );
	}
};

TEST( Downloader, RunsRegisteredModuleAndAwaitsHostCallbacks )
{
	folly::SingletonVault::singleton()->registrationComplete();
	IOUring::init();
	const ParserDirectory parsers;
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
			await importRecord(session, "child.bin");
			const duplicate = await session.queueFollow("/parent");
			if (duplicate.status !== "already_explored") throw new Error("Unexpected duplicate status");
			return;
		}
		if (input.url.endsWith("/parent")) {
			this.parentWaiting = true;
			await idhan.fetchUrlState(input.url);
			await importRecord(session, "parent-first.bin");
			session.queueFollow({url: "/later", tags: {fixture: ["saved"]}});
			const child = await session.queueFollow("/child");
			if (child.status !== "completed") throw new Error("Child did not complete");
			if (child.imports.length !== 1 || child.imports[0].recordId !== 201) throw new Error("Wrong child imports");
			await importRecord(session, "parent-second.bin");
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
	entry->completion->imported( { .record_id = 42 } );
	const auto active { session.progress() };
	ASSERT_EQ( active.urls.size(), 1u );
	EXPECT_EQ( active.urls[ 0u ][ "status" ].asString(), "running" );
	EXPECT_EQ( active.urls[ 0u ][ "imports" ][ 0u ][ "recordId" ].asInt(), 42 );
	session.finish( *entry, "failed", "Parser failed after an import" );
	const auto failed { session.progress() };
	EXPECT_TRUE( failed.failed );
	EXPECT_EQ( failed.urls[ 0u ][ "status" ].asString(), "failed" );
	EXPECT_EQ( failed.urls[ 0u ][ "imports" ][ 0u ][ "recordId" ].asInt(), 42 );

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
	const auto drained { draining->progress() };
	ASSERT_EQ( drained.pending, 1u );
	ASSERT_EQ( drained.urls.size(), 4u );
	const auto& parent { drained.urls[ 0u ] };
	const auto& later { drained.urls[ 1u ] };
	const auto& child { drained.urls[ 2u ] };
	const auto& duplicate { drained.urls[ 3u ] };
	EXPECT_EQ( parent[ "status" ].asString(), "completed" );
	ASSERT_EQ( parent[ "imports" ].size(), 2u );
	EXPECT_EQ( parent[ "imports" ][ 0u ][ "recordId" ].asInt(), 101 );
	EXPECT_FALSE( parent[ "imports" ][ 0u ][ "existing" ].asBool() );
	EXPECT_EQ( parent[ "imports" ][ 1u ][ "recordId" ].asInt(), 102 );
	EXPECT_TRUE( parent[ "imports" ][ 1u ][ "existing" ].asBool() );
	EXPECT_EQ( later[ "status" ].asString(), "queued" );
	EXPECT_EQ( later[ "parent_id" ], parent[ "id" ] );
	EXPECT_EQ( child[ "status" ].asString(), "completed" );
	EXPECT_EQ( child[ "parent_id" ], parent[ "id" ] );
	ASSERT_EQ( child[ "imports" ].size(), 1u );
	EXPECT_EQ( child[ "imports" ][ 0u ][ "recordId" ].asInt(), 201 );
	EXPECT_EQ( duplicate[ "status" ].asString(), "already_explored" );
	EXPECT_EQ( duplicate[ "parent_id" ], child[ "id" ] );

	auto persistence { std::make_shared< RecordingSessionPersistence >() };
	const std::string root_url { "https://fixture.test/parent" };
	auto identity { downloader.identify( root_url ) };
	SessionEntry root {
		.url = root_url,
		.tags = {},
		.normalized_url = std::move( identity.normalized ),
		.id = 1,
		.comparison_key = std::move( identity.comparison_key )
	};
	persistence->entries.emplace( root.id, root );
	persistence->states.emplace( root.id, "pending" );
	auto durable { std::make_shared< Session >( downloader, persistence ) };
	durable->schedule( std::move( root ) );
	host->stop_on_lookup = durable;
	folly::coro::blockingWait( downloader.runSession( durable, host ) );
	ASSERT_EQ( persistence->entries.size(), 3u );
	EXPECT_EQ( persistence->states.at( 1 ), "completed" );
	EXPECT_EQ( persistence->imports.at( 1 ), ( std::vector< RecordID > { 101, 102 } ) );
	for ( const auto& [ id, saved ] : persistence->entries )
	{
		if ( id == 1 ) continue;

		EXPECT_EQ( saved.parent_id, 1 );
		if ( saved.url.ends_with( "/child" ) )
		{
			EXPECT_EQ( persistence->states.at( id ), "completed" );
			EXPECT_EQ( persistence->imports.at( id ), ( std::vector< RecordID > { 201 } ) );
		}
		else
		{
			EXPECT_EQ( persistence->states.at( id ), "pending" );
			EXPECT_EQ( saved.tags[ "fixture" ][ 0u ].asString(), "saved" );
		}
	}

	auto detached {
		std::make_shared< Session >( downloader, std::vector< std::string > { "https://fixture.test/detached" } )
	};
	host->stop_on_lookup = detached;
	folly::coro::blockingWait( downloader.runSession( detached, host ) );
	EXPECT_FALSE( detached->hasPending() );
	EXPECT_EQ( host->looked_up, "https://fixture.test/detached-finished" );
	const auto progress { detached->progress() };
	EXPECT_EQ( progress.running, 0u );
	EXPECT_EQ( progress.pending, 0u );
	ASSERT_EQ( progress.results.size(), 2u );
	for ( const auto& result : progress.results ) EXPECT_EQ( result[ "status" ].asString(), "completed" );
}

} // namespace idhan::downloader::tests
