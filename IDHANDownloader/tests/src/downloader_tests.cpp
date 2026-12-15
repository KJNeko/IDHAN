#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/coro/Sleep.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "FetchHTTPFixture.hpp"
#include "idhan/downloader/Downloader.hpp"
#include "idhan/downloader/HttpUrl.hpp"
#include "idhan/downloader/OAuthAuthorizationRequired.hpp"
#include "idhan/downloader/OAuthCodeFlow.hpp"
#include "idhan/downloader/Session.hpp"
#include "idhan/downloader/session/ParserHost.hpp"
#include "idhan/downloader/session/QueuedImport.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::downloader::tests
{

class RecordingHost final : public ParserHost
{
  public:

	std::string looked_up;
	std::string seen_query;
	bool subscription {};
	std::optional< std::int64_t > last_subscription_run {};
	std::vector< std::string > followed;
	Json::Value follow_tags;
	std::string reused_url;
	bool reuse_import {};
	std::size_t learned_hosts {};
	std::optional< ParserImport > downloaded {};
	std::optional< std::string > queued_import_url {};
	bool queue_import {};
	std::optional< std::map< std::string, std::string > > subscription_values {};
	std::map< std::string, std::optional< std::chrono::seconds > > subscription_lifetimes {};

	folly::coro::Task< Json::Value > secrets( std::string ) override { co_return Json::Value { Json::objectValue }; }

	std::optional< std::string > loadValue( const std::string&, const std::string& ) override { return std::nullopt; }

	folly::coro::Task< std::shared_ptr< QueuedImport > > queueUrlImport( const UrlImport& job ) override
	{
		if ( !queue_import ) co_return nullptr;

		queued_import_url = job.request.url;
		co_return QueuedImport::settled( { .state = ImportState::failed, .error = "fixture failure" } );
	}

	void storeValue( const std::string&, const std::string&, std::string, std::chrono::seconds ) override {}

	bool eraseValue( const std::string&, const std::string& ) override { return false; }

	Json::Value options( std::string_view parser ) override
	{
		Json::Value result { Json::objectValue };
		result[ "parser" ] = std::string { parser };
		return result;
	}

	folly::coro::Task< bool > reuseUrlImport(
		const std::string& url,
		const Json::Value&,
		std::optional< std::chrono::system_clock::time_point > ) override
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

	bool isSubscription() const override { return subscription; }

	bool hasSubscriptionValues() const override { return subscription_values.has_value(); }

	folly::coro::Task< std::optional< std::int64_t > > subscriptionLastRun() override
	{
		co_return last_subscription_run;
	}

	folly::coro::Task< std::optional< std::string > > loadSubscriptionValue( std::string key ) override
	{
		const auto found { subscription_values->find( key ) };
		if ( found == subscription_values->end() ) co_return std::nullopt;

		co_return found->second;
	}

	folly::coro::Task<> storeSubscriptionValue(
		std::string key,
		std::string json,
		std::optional< std::chrono::seconds > lifetime ) override
	{
		subscription_lifetimes.insert_or_assign( key, lifetime );
		subscription_values->insert_or_assign( std::move( key ), std::move( json ) );
		co_return;
	}

	folly::coro::Task< bool > eraseSubscriptionValue( std::string key ) override
	{
		co_return subscription_values->erase( key ) != 0;
	}

	folly::coro::Task< bool > seenUrl( std::string url ) override
	{
		seen_query = std::move( url );
		co_return true;
	}

	folly::coro::Task< js::UrlLookupState > lookupUrl( std::string url ) override
	{
		looked_up = std::move( url );
		co_return js::UrlLookupState { .type = js::UrlKind::post, .seen = true };
	}

	folly::coro::Task< ImportOutcome > importFile( ParserImport file ) override
	{
		if ( file.filename == "post.bin" )
		{
			EXPECT_FALSE( file.sourceTime() ) << "A Blob import without postedAt carried a time";
			co_return ImportOutcome { .record_id = 101 };
		}

		if ( file.filename == "dated.bin" || file.filename == "recommending.bin" )
		{
			downloaded = std::move( file );
			co_return ImportOutcome { .record_id = 102 };
		}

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

TEST( DownloaderOAuth, UsesTheRFC7636ChallengeAndUnpaddedRandomVerifiers )
{
	EXPECT_EQ(
		oauthCodeChallenge( "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk" ),
		"E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM" );
	const auto verifier { randomOAuthValue() };
	EXPECT_EQ( verifier.size(), 43u );
	EXPECT_EQ(
		verifier.find_first_not_of( "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_" ),
		std::string::npos );
	EXPECT_NE( randomOAuthValue(), verifier );
}

TEST( DownloaderOAuth, BindsManualCallbacksToTheExpectedRedirectAndState )
{
	constexpr std::string_view redirect { "https://auth.fixture.test/callback" };
	EXPECT_EQ(
		oauthCallbackCode( "https://auth.fixture.test/callback?state=expected&code=a%2Bb%3Dc", redirect, "expected" ),
		"a+b=c" );
	EXPECT_EQ(
		oauthCallbackCode( "https://auth.fixture.test/callback?state=provider&code=valid", redirect, "" ), "valid" );
	EXPECT_FALSE(
		oauthCallbackCode( "https://auth.fixture.test/callback?state=wrong&code=valid", redirect, "expected" ) );
	EXPECT_FALSE( oauthCallbackCode( "https://auth.fixture.test/callback?code=first&code=second", redirect, "" ) );
	EXPECT_FALSE(
		oauthCallbackCode( "https://auth.fixture.test/callback?code=valid&error=access_denied", redirect, "" ) );
	EXPECT_FALSE( oauthCallbackCode( "https://auth.fixture.test/callback?code=invalid%0A", redirect, "" ) );
	EXPECT_FALSE( oauthCallbackCode( "https://auth.fixture.test/callback-extra?code=valid", redirect, "" ) );
	EXPECT_FALSE( oauthCallbackCode( "https://other.fixture.test/callback?code=valid", redirect, "" ) );
	EXPECT_FALSE( oauthCallbackCode( "http://auth.fixture.test/callback?code=valid", redirect, "" ) );
}

TEST( Downloader, ReadsProviderOAuthMetadataAndPropagatesAuthorizationDeferral )
{
	folly::SingletonVault::singleton()->registrationComplete();
	const ParserDirectory parsers;
	{
		std::ofstream module { parsers.path() / "fixture.mjs" };
		module << R"js(
export const urlClasses = [{id: "fixture", version: 1, hosts: ["fixture.test"], parser: "fixture",
    url_patterns: [{name: "Post", generator: "post", patterns: [{pathname: "/post"}]}]}];
export default class Fixture {
    static metadata = {formatVersion: 1, sdkVersion: "test", id: "fixture", version: 1, discoveries: [],
        options: [{name: "oauth", type: "boolean", default: true, description: "Enable OAuth"}],
        handlers: [{id: "post", method: "post", parameters: {}}],
        oauth: {tokenUrl: "https://auth.fixture.test/token", credentialsHost: "fixture.test",
            headers: {"X-Provider": "fixture"}, tokenParameters: {scope: "read"},
            authorization: {url: "https://auth.fixture.test/login", redirectUri: "https://auth.fixture.test/callback",
                parameters: {response_type: "code"}, exchangeParameters: {confirm: "true"}}}};
    async post() {
        const error = new Error("Authorization expired");
        error.name = "OAuthAuthorizationRequired";
        throw error;
    }
}
)js";
		ASSERT_TRUE( module );
	}

	folly::CPUThreadPoolExecutor pool { 2 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const Downloader downloader { parsers.path(), js::JSExecutors { folly::SerialExecutor::create( work ), work } };
	const auto oauth { downloader.oauthFor( "fixture" ) };
	ASSERT_TRUE( oauth );
	EXPECT_TRUE( oauth->enabled_by_default );
	EXPECT_EQ( oauth->token_url, "https://auth.fixture.test/token" );
	EXPECT_EQ( oauth->credentials_host, "fixture.test" );
	EXPECT_EQ( oauth->headers, ( ParserOAuth::Fields { { "X-Provider", "fixture" } } ) );
	EXPECT_EQ( oauth->token_parameters, ( ParserOAuth::Fields { { "scope", "read" } } ) );
	ASSERT_TRUE( oauth->authorization );
	EXPECT_EQ( oauth->authorization->url, "https://auth.fixture.test/login" );
	EXPECT_EQ( oauth->authorization->redirect_uri, "https://auth.fixture.test/callback" );
	EXPECT_EQ( oauth->authorization->parameters, ( ParserOAuth::Fields { { "response_type", "code" } } ) );
	EXPECT_EQ( oauth->authorization->exchange_parameters, ( ParserOAuth::Fields { { "confirm", "true" } } ) );
	EXPECT_TRUE( oauth->authorization->send_state );
	EXPECT_THROW(
		folly::coro::blockingWait( downloader.run( "https://fixture.test/post", std::make_shared< RecordingHost >() ) ),
		OAuthAuthorizationRequired );
}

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
        const queued = await session.import("https://CDN.discordapp.com:443/attachments/1/2/a.png?hm=signature&ex=expiry", {});
        const status = await queued.status();
        if (status.state !== "failed" || status.succeeded || status.error !== "fixture failure")
            throw new Error("Unexpected import status " + JSON.stringify(status));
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
	host->queue_import = true;
	std::vector< Json::Value > stats;
	Session session {
		downloader,
		UnmatchedURL::return_unhandled,
		[ &stats ]( std::string_view type, Json::Value data )
		{
			EXPECT_EQ( type, "downloader.stats" );
			stats.push_back( std::move( data ) );
		}
	};
	bool completed {};
	folly::coro::blockingWait( session.enqueue(
		SessionEntry {
			.url = {},
			.host = host,
			.complete = [ &completed ]( folly::Try< bool > result ) -> folly::coro::Task<>
			{
			completed = result.value();
			co_return;
			},
			.source = Session::Source::root,
			.generator = std::move( invocation ),
			.item_id = 41 } ) );
	host->reuse_import = true;
	folly::coro::blockingWait( session.enqueue(
		SessionEntry {
			.url = "https://fixture.test/file",
			.host = host,
			.complete = []( folly::Try< bool > result ) -> folly::coro::Task<>
			{
				EXPECT_TRUE( result.value() );
				co_return;
			},
			.source = Session::Source::root,
			.url_import = UrlImport { { .url = "https://fixture.test/file" }, {}, {} },
			.item_id = 42 } ) );
	folly::coro::blockingWait( session.drain() );
	EXPECT_TRUE( completed );
	EXPECT_EQ( host->followed, ( std::vector< std::string > { "https://fixture.test/result" } ) );
	EXPECT_EQ( host->queued_import_url, "https://CDN.discordapp.com:443/attachments/1/2/a.png?hm=signature&ex=expiry" );
	ASSERT_FALSE( stats.empty() );
	EXPECT_EQ( stats.front()[ "incoming" ][ "item_ids" ][ 0 ].asInt(), 41 );
	EXPECT_TRUE(
		std::ranges::any_of(
			stats,
			[]( const auto& snapshot )
			{
				const auto& queue { snapshot[ "parser_queues" ][ 0 ] };
				return queue[ "parser" ].asString() == "fixture" && queue[ "active_item_id" ].asInt() == 41;
			} ) );
	EXPECT_TRUE(
		std::ranges::any_of(
			stats,
			[]( const auto& snapshot )
			{ return snapshot[ "import_queue" ][ "active_item_ids" ][ 0 ].asInt() == 42; } ) );
	EXPECT_EQ( stats.back()[ "queued_items" ].asInt(), 0 );
	EXPECT_EQ( stats.back()[ "active_items" ].asInt(), 0 );

	stats.clear();
	folly::coro::blockingWait( session.enqueue(
		downloader.resolveGenerator( "fixture:search", {} ),
		host,
		[]( folly::Try< bool > result ) -> folly::coro::Task<>
		{
			EXPECT_TRUE( result.value() );
			co_return;
		} ) );
	folly::coro::blockingWait( session.drain() );
	EXPECT_TRUE(
		std::ranges::any_of( stats, []( const auto& snapshot ) { return snapshot[ "active_items" ].asInt() == 1; } ) );
	EXPECT_EQ( stats.back()[ "active_items" ].asInt(), 0 );
}

TEST( Downloader, DiscardsUndeclaredGeneratorParametersButRequiresDeclaredOnes )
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
        handlers: [{id: "search", method: "search", parameters: {tags: {name: "Tags", type: "string"}}}]};
    async search() {}
}
)js";
		ASSERT_TRUE( module );
	}

	folly::CPUThreadPoolExecutor pool { 1 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const Downloader downloader { parsers.path(), js::JSExecutors { folly::SerialExecutor::create( work ), work } };

	const auto invocation { downloader.resolveGenerator(
		"fixture:search", { { "tags", std::string { "cat" } }, { "removed", std::int64_t { 20 } } } ) };
	EXPECT_EQ( invocation.params, ( URLCaptures { { "tags", "cat" } } ) );

	EXPECT_THROW(
		(void)downloader.resolveGenerator( "fixture:search", { { "removed", std::string { "cat" } } } ),
		std::invalid_argument );
}

TEST( Downloader, GivesSubscriptionWorkTheLastRunAndPersistentKeyValueStore )
{
	folly::SingletonVault::singleton()->registrationComplete();
	const ParserDirectory parsers;
	{
		std::ofstream module { parsers.path() / "fixture.mjs" };
		module << R"js(
export const urlClasses = [{id: "fixture", version: 1, hosts: ["fixture.test"], parser: "fixture",
    url_patterns: [{name: "Remember", generator: "remember", patterns: [{pathname: "/remember"}]}]}];
export default class Fixture {
    static metadata = {formatVersion: 1, sdkVersion: "test", id: "fixture", version: 1, options: [], discoveries: [],
        handlers: [{id: "remember", method: "remember", parameters: {}}]};
    async remember(input, session) {
        const store = session.subscriptionKv;
        if (store === undefined) {
            if (session.subscription !== undefined) throw new Error("Unexpected subscription context");
            await session.queueFollow(input.domain + "/no-store");
            return;
        }
        const expected = session.isSubscription ? 1700000000 : null;
        if (session.subscription?.last_run !== expected) throw new Error("Wrong subscription timestamp");
        const before = await store.get("seen");
        if (before !== undefined) throw new Error("Unexpected stored value " + JSON.stringify(before));

        await store.set("seen", ["101", "102"]);
        await store.set("temporary", {page: 1}, 60);
        const after = await store.get("seen");
        if (JSON.stringify(after) !== '["101","102"]') throw new Error("Unexpected round trip " + JSON.stringify(after));

        if (!(await store.delete("temporary"))) throw new Error("Delete missed the entry");
        if (await store.delete("temporary")) throw new Error("Deleted the entry twice");
    }
}
)js";
		ASSERT_TRUE( module );
	}

	folly::CPUThreadPoolExecutor pool { 2 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const Downloader downloader { parsers.path(), js::JSExecutors { folly::SerialExecutor::create( work ), work } };

	const auto run = [ & ]( const std::shared_ptr< RecordingHost >& host )
	{
		Session session { downloader, UnmatchedURL::return_unhandled, {} };
		std::optional< bool > completed;
		folly::coro::blockingWait( session.enqueue(
			SessionEntry {
				.url = {},
				.host = host,
				.complete = [ &completed ]( folly::Try< bool > result ) -> folly::coro::Task<>
				{
					completed = result.hasValue() && result.value();
					if ( result.hasException() ) ADD_FAILURE() << result.exception().what();
					co_return;
				},
				.source = Session::Source::root,
				.generator = downloader.resolveGenerator( "fixture:remember", {} ),
				.item_id = 51 } ) );
		folly::coro::blockingWait( session.drain() );
		return completed;
	};

	const auto outside { std::make_shared< RecordingHost >() };
	EXPECT_EQ( run( outside ), true );
	EXPECT_EQ( outside->followed, ( std::vector< std::string > { "https://fixture.test/no-store" } ) );

	const auto subscribed { std::make_shared< RecordingHost >() };
	subscribed->subscription_values.emplace();
	EXPECT_EQ( run( subscribed ), true );
	EXPECT_TRUE( subscribed->followed.empty() );
	EXPECT_EQ(
		*subscribed->subscription_values, ( std::map< std::string, std::string > { { "seen", R"(["101","102"])" } } ) );
	EXPECT_EQ( subscribed->subscription_lifetimes.at( "seen" ), std::nullopt );
	EXPECT_EQ( subscribed->subscription_lifetimes.at( "temporary" ), std::chrono::seconds { 60 } );

	const auto returning { std::make_shared< RecordingHost >() };
	returning->subscription = true;
	returning->subscription_values.emplace();
	returning->last_subscription_run = 1700000000;
	EXPECT_EQ( run( returning ), true );
}

TEST( Downloader, RunsQueuedImportsAtTheSameTime )
{
	folly::SingletonVault::singleton()->registrationComplete();
	folly::CPUThreadPoolExecutor pool { 2 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const Downloader downloader {
		IDHAN_TEST_PARSER_DIR, js::JSExecutors { folly::SerialExecutor::create( work ), work }
	};
	const auto host { std::make_shared< RecordingHost >() };
	Session session { downloader };
	int running {};
	int most_running {};
	const auto importEntry = [ & ]( const SessionUrlID item )
	{
		return SessionEntry {
			.url = "https://fixture.test/file",
			.host = host,
			.complete = []( folly::Try< bool > ) -> folly::coro::Task<> { co_return; },
			.source = Session::Source::root,
			.start = [ & ]() -> folly::coro::Task< bool >
			{
				most_running = std::max( most_running, ++running );
				co_await folly::coro::sleep( std::chrono::milliseconds { 50 } );
				--running;
				co_return false;
			},
			.url_import = UrlImport { { .url = "https://fixture.test/file" }, {}, {} },
			.item_id = item
		};
	};

	folly::coro::blockingWait( session.enqueue( importEntry( 1 ) ) );
	folly::coro::blockingWait( session.enqueue( importEntry( 2 ) ) );
	folly::coro::blockingWait( session.drain() );

	EXPECT_EQ( most_running, 2 );
}

TEST( Downloader, SkipsRecognizedUrlsWithoutAGenerator )
{
	folly::SingletonVault::singleton()->registrationComplete();
	folly::CPUThreadPoolExecutor pool { 2 };
	const auto work { folly::getKeepAliveToken( pool ) };
	const Downloader downloader {
		IDHAN_TEST_PARSER_DIR, js::JSExecutors { folly::SerialExecutor::create( work ), work }
	};
	const auto host { std::make_shared< RecordingHost >() };
	host->reuse_import = true;
	EXPECT_TRUE(
		folly::coro::blockingWait( downloader.run(
			"https://e621.net/posts?md5=052c18dfb96e6115a05a973b71f0527d", host, UnmatchedURL::import_directly ) ) );
	EXPECT_TRUE( host->reused_url.empty() );
}

TEST( Downloader, ReusesKnownUrlBeforeDownloading )
{
	const auto host { std::make_shared< RecordingHost >() };
	host->reuse_import = true;
	UrlImport job { .request = { .url = "https://fixture.test/file.png" }, .filename = "file.png", .metadata = {} };
	folly::coro::blockingWait( importUrl( nullptr, host, std::move( job ), {} ) );
	EXPECT_EQ( host->reused_url, "https://fixture.test/file.png" );
}

TEST( Downloader, ReportsUnsupportedUrlSchemeWithoutExposingTheUrl )
{
	try
	{
		(void)parseHttpUrl( "mailto:private@example.test?body=secret", nullptr, "metadata.discoveredUrls[]" );
		FAIL() << "Expected a non-HTTP URL to be rejected";
	}
	catch ( const std::invalid_argument& error )
	{
		EXPECT_STREQ(
			error.what(), "Expected an HTTP or HTTPS URL for metadata.discoveredUrls[], got scheme 'mailto'" );
	}
}

static constexpr std::chrono::sys_seconds fixture_last_modified { std::chrono::seconds { 1445412480 } };

class DownloaderRemoteTime : public ::testing::Test
{
  protected:

	js::tests::FetchHTTPFixture m_http {};

	void SetUp() override
	{
		static const bool initialized {
			[]
			{
				folly::SingletonVault::singleton()->registrationComplete();
				IOUring::init();
				return true;
			}()
		};
		(void)initialized;
		network::ctx()->setHostLanes(
			js::tests::FetchHTTPFixture::loopbackLanes( network::HostLanePolicy { .concurrency = 4 } ) );
	}

	void TearDown() override { network::deinit(); }

	struct ImportedTimes
	{
		std::optional< std::chrono::system_clock::time_point > source_time {};
		std::optional< std::chrono::system_clock::time_point > remote_mtime {};
	};

	ImportedTimes download(
		const std::string_view path,
		const std::optional< std::chrono::sys_seconds > posted_at = std::nullopt )
	{
		Json::Value metadata { Json::objectValue };
		if ( posted_at ) metadata[ "postedAt" ] = Json::Int64 { posted_at->time_since_epoch().count() };

		const auto host { std::make_shared< RecordingHost >() };
		UrlImport job { .request = { .url = m_http.origin() + std::string { path } },
		                .filename = "dated.bin",
		                .metadata = std::move( metadata ) };
		folly::coro::blockingWait( importUrl( network::ctx(), host, std::move( job ), {} ) );

		EXPECT_TRUE( host->downloaded ) << "The download was not imported";
		if ( !host->downloaded ) return {};

		return { host->downloaded->sourceTime(), host->downloaded->remote_mtime };
	}
};

TEST_F( DownloaderRemoteTime, ImportsTheLastModifiedTimeOfTheDownload )
{
	EXPECT_EQ( download( "/dated" ).source_time, fixture_last_modified );
}

TEST_F( DownloaderRemoteTime, ImportsNoTimeWithoutLastModified )
{
	EXPECT_EQ( download( "/small" ).source_time, std::nullopt );
}

TEST_F( DownloaderRemoteTime, KeepsTheDownloadTimeWhenItIsOlderThanThePostTime )
{
	const auto posted_at { fixture_last_modified + std::chrono::days { 1 } };
	EXPECT_EQ( download( "/dated", posted_at ).source_time, fixture_last_modified );
}

TEST_F( DownloaderRemoteTime, UsesThePostTimeWhenItIsOlderThanTheDownloadTime )
{
	const auto posted_at { fixture_last_modified - std::chrono::days { 1 } };
	EXPECT_EQ( download( "/dated", posted_at ).source_time, posted_at );
}

TEST_F( DownloaderRemoteTime, KeepsTheDownloadTimeForTheFileWhenThePostTimeIsOlder )
{
	const auto posted_at { fixture_last_modified - std::chrono::days { 1 } };
	const auto imported { download( "/dated", posted_at ) };
	EXPECT_EQ( imported.source_time, posted_at );
	EXPECT_EQ( imported.remote_mtime, fixture_last_modified );
}

TEST_F( DownloaderRemoteTime, UsesThePostTimeWithoutLastModified )
{
	const auto posted_at { fixture_last_modified };
	EXPECT_EQ( download( "/small", posted_at ).source_time, posted_at );
}

TEST_F( DownloaderRemoteTime, IgnoresAPostTimeNearTheEpoch )
{
	EXPECT_EQ( download( "/dated", std::chrono::sys_seconds {} ).source_time, fixture_last_modified );
}

TEST( DownloaderRemoteTimeChecks, DropsTimesNearTheEpoch )
{
	const std::chrono::sys_seconds epoch {};
	const auto now { std::chrono::system_clock::now() };

	EXPECT_EQ( sensibleFileTime( epoch, now ), std::nullopt );
	EXPECT_EQ( sensibleFileTime( epoch + std::chrono::days { 7 }, now ), std::nullopt );

	const auto first_sensible { epoch + std::chrono::days { 7 } + std::chrono::seconds { 1 } };
	EXPECT_EQ( sensibleFileTime( first_sensible, now ), first_sensible );
}

TEST( DownloaderRemoteTimeChecks, ClampsFutureTimesIntoThePast )
{
	const auto now { std::chrono::system_clock::now() };
	const auto future { now + std::chrono::hours { 1 } };

	EXPECT_EQ( sensibleFileTime( future, now ), now - std::chrono::seconds { 30 } );
	EXPECT_EQ( sensibleFileTime( std::nullopt, now ), std::nullopt );
}

TEST( Downloader, ResolvesRecommendedSubscriptionsAgainstTheParserAndSite )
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
		url_patterns: [
			{name: "Post", generator: "post", patterns: [{pathname: "/post"}]},
			{name: "Invalid", generator: "post", patterns: [{pathname: "/invalid"}]}
		]
	}
];
)js";
		ASSERT_TRUE( classes );
	}
	{
		std::ofstream module { parsers.path() / "test.mjs" };
		module << R"js(
export default class Fixture {
	static metadata = {
		formatVersion: 1, sdkVersion: "test", id: "fixture", version: 1,
		options: [], discoveries: [], handlers: [{id: "post", method: "post", parameters: {}}]
	};

	async post(input, session) {
		const invalid = new URL(input.url).pathname === "/invalid";
		const file = await idhan.createFile();
		await file.writable.write(new Uint8Array([1]));
		await session.import(file, {
			filename: "recommending.bin",
			recommendedSubscriptions: [
				{generator: "search", params: {tags: "artist", page: 2}},
				{generator: "user", params: {id: invalid ? true : "7"}, label: "Artist"}
			]
		});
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

	ASSERT_TRUE( folly::coro::blockingWait( downloader.run( "https://fixture.test/post", host ) ) );
	ASSERT_TRUE( host->downloaded );

	const auto& recommended { host->downloaded->metadata[ "recommendedSubscriptions" ] };
	ASSERT_TRUE( recommended.isArray() );
	ASSERT_EQ( recommended.size(), 2u );
	EXPECT_EQ( recommended[ 0u ][ "generator" ].asString(), "fixture:search" );
	EXPECT_EQ( recommended[ 0u ][ "origin" ].asString(), "https://fixture.test" );
	EXPECT_EQ( recommended[ 0u ][ "params" ][ "tags" ].asString(), "artist" );
	EXPECT_TRUE( recommended[ 0u ][ "params" ][ "page" ].isIntegral() );
	EXPECT_EQ( recommended[ 0u ][ "params" ][ "page" ].asInt64(), 2 );
	EXPECT_FALSE( recommended[ 0u ].isMember( "label" ) );
	EXPECT_EQ( recommended[ 1u ][ "generator" ].asString(), "fixture:user" );
	EXPECT_EQ( recommended[ 1u ][ "label" ].asString(), "Artist" );

	host->downloaded.reset();
	EXPECT_THROW(
		(void)folly::coro::blockingWait( downloader.run( "https://fixture.test/invalid", host ) ), std::runtime_error );
	EXPECT_FALSE( host->downloaded ) << "A file with an invalid recommendation was imported";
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
			{name: "Error", generator: "post", patterns: [{pathname: "/error"}]},
			{name: "Missing generator", generator: "missing", patterns: [{pathname: "/missing"}]},
			{name: "File", type: "file", patterns: [{pathname: "/file.png"}]},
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
		if (new URL(input.url).pathname === "/error") throw new Error("fixture parser failure");
		const state = await idhan.fetchUrlState(input.url);
		if (!state.seen || state.type !== "post" || session.options.parser !== "fixture") {
			throw new Error("Unexpected host state");
		}
		const info = await session.urlInfo(input.url);
		if (!session.isSubscription || !(await session.seenUrl("/seen")) || info.type !== "post") {
			throw new Error("Unexpected session state");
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
	host->subscription = true;

	try
	{
		(void)folly::coro::blockingWait( downloader.run( "https://fixture.test/error", host ) );
		FAIL() << "Expected the parser exception to reach the caller";
	}
	catch ( const std::runtime_error& error )
	{
		const std::string_view message { error.what() };
		EXPECT_TRUE( message.contains( "Parser fixture.post on https://fixture.test failed" ) ) << message;
		EXPECT_TRUE( message.contains( "fixture parser failure" ) ) << message;
		EXPECT_TRUE( message.contains( "test.mjs" ) ) << message;
	}

	EXPECT_FALSE( folly::coro::blockingWait( downloader.run( "https://fixture.test/unmatched", host ) ) );
	EXPECT_TRUE( folly::coro::blockingWait( downloader.run( "https://fixture.test/post", host ) ) );
	EXPECT_EQ( host->looked_up, "https://fixture.test/post" );
	EXPECT_EQ( host->seen_query, "https://fixture.test/seen" );
	EXPECT_EQ(
		host->followed, ( std::vector< std::string > { "https://fixture.test/first", "https://fixture.test/next" } ) );
	ASSERT_TRUE( host->follow_tags[ "fixture" ].isArray() );
	ASSERT_EQ( host->follow_tags[ "fixture" ].size(), 1u );
	EXPECT_EQ( host->follow_tags[ "fixture" ][ 0u ].asString(), "queued" );
	EXPECT_FALSE( folly::coro::blockingWait( downloader.run( "https://orphan.test/post", host ) ) );
	EXPECT_FALSE( folly::coro::blockingWait( downloader.run( "https://fixture.test/missing", host ) ) );
	EXPECT_TRUE( folly::coro::blockingWait( downloader.run( "https://fixture.test/no-generator", host ) ) );

	host->reuse_import = true;
	EXPECT_TRUE( folly::coro::blockingWait( downloader.run( "https://learned.test/file.png", host ) ) );
	EXPECT_EQ( host->reused_url, "https://learned.test/file.png" );
	host->reuse_import = false;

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
