#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "FetchHTTPFixture.hpp"
#include "idhan/downloader/ParserRegistry.hpp"
#include "idhan/downloader/bindings/fetch/BufferedResponse.hpp"
#include "idhan/downloader/bindings/fetch/HostLanes.hpp"
#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"
#include "idhan/downloader/manifest/RequestRate.hpp"
#include "idhan/downloader/manifest/URLClassHost.hpp"

namespace idhan::js::tests
{

using namespace std::chrono_literals;
using network::HostLanePolicy;
using network::HostLaneRate;
using network::HostLanes;
using network::NetworkContext;

TEST( HostLanes, ResolvesExactAndSubdomainHosts )
{
	HostLanes lanes {};
	lanes.add( "Example.com", false, HostLanePolicy { .concurrency = 3 } );
	lanes.add( "shared.test", true, HostLanePolicy { .concurrency = 4 } );
	lanes.add( "*.wild.test", false, HostLanePolicy { .concurrency = 5 } );
	lanes.add( "example.com", false, HostLanePolicy { .concurrency = 9 } );

	const auto exact { lanes.resolve( "example.com." ) };
	EXPECT_EQ( exact.key, "example.com" );
	EXPECT_EQ( exact.policy.concurrency, 3 );

	EXPECT_EQ( lanes.resolve( "cdn.example.com" ).policy.concurrency, 1 );

	const auto shared { lanes.resolve( "a.b.shared.test" ) };
	EXPECT_EQ( shared.key, "a.b.shared.test" );
	EXPECT_EQ( shared.policy.concurrency, 4 );

	EXPECT_EQ( lanes.resolve( "wild.test" ).policy.concurrency, 5 );
	EXPECT_EQ( lanes.resolve( "x.wild.test" ).policy.concurrency, 5 );
}

TEST( HostLanes, UnmatchedHostsUseTheFallbackPolicy )
{
	const auto fallback { HostLanes {}.resolve( "unknown.test" ) };
	EXPECT_EQ( fallback.key, "unknown.test" );
	ASSERT_TRUE( fallback.policy.rate.has_value() );
	EXPECT_EQ( fallback.policy.rate->requests, 1 );
	EXPECT_EQ( fallback.policy.rate->window, 2s );
	EXPECT_EQ( fallback.policy.concurrency, 1 );
}

TEST( HostLanes, AppliesParserManifestRates )
{
	const ParserRegistry registry { IDHAN_TEST_PARSER_DIR };
	const auto lanes { registry.hostLanes() };

	for ( const auto* host : { "www.pixiv.net", "i.pximg.net" } )
	{
		const auto pixiv { lanes.resolve( host ).policy };
		ASSERT_TRUE( pixiv.rate.has_value() ) << host;
		EXPECT_EQ( pixiv.rate->requests, 1 ) << host;
		EXPECT_EQ( pixiv.rate->window, 5s ) << host;
		EXPECT_EQ( pixiv.concurrency, 1 ) << host;
	}

	const auto gelbooru { lanes.resolve( "gelbooru.com" ).policy };
	ASSERT_TRUE( gelbooru.rate.has_value() );
	EXPECT_EQ( gelbooru.rate->requests, 5 );
	EXPECT_EQ( gelbooru.rate->window, 1s );
	EXPECT_EQ( gelbooru.concurrency, 1 );

	const auto images { lanes.resolve( "img4.gelbooru.com" ).policy };
	ASSERT_TRUE( images.rate.has_value() );
	EXPECT_EQ( images.rate->requests, 2 );
	EXPECT_EQ( images.concurrency, 2 );
	ASSERT_EQ( images.retries.size(), 1u );
	EXPECT_EQ( images.retries.front().code, 404 );
	EXPECT_EQ( images.retries.front().count, 3u );
	EXPECT_EQ( images.retries.front().wait, 10s );
	EXPECT_TRUE( gelbooru.retries.empty() );

	const auto e621 { lanes.resolve( "static1.e621.net" ).policy };
	ASSERT_TRUE( e621.rate.has_value() );
	EXPECT_EQ( e621.rate->requests, 1 );
	EXPECT_EQ( e621.rate->window, 1s );

	const auto mega { lanes.resolve( "gfs1.userstorage.mega.co.nz" ).policy };
	EXPECT_FALSE( mega.rate.has_value() );
	EXPECT_EQ( mega.concurrency, 4 );

	const auto twitter { lanes.resolve( "x.com" ).policy };
	ASSERT_TRUE( twitter.rate.has_value() );
	EXPECT_EQ( twitter.rate->requests, 1 );
	EXPECT_EQ( twitter.rate->window, 5s );
}

TEST( HostLanes, AppliesParserManifestUserAgents )
{
	const ParserRegistry registry { IDHAN_TEST_PARSER_DIR };
	const auto lanes { registry.hostLanes() };

	const auto pixiv_site { lanes.resolve( "www.pixiv.net" ).policy.user_agent };
	ASSERT_TRUE( pixiv_site.has_value() );
	EXPECT_TRUE( pixiv_site->starts_with( "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:" ) );
	EXPECT_EQ( lanes.resolve( "i.pximg.net" ).policy.user_agent, pixiv_site );

	EXPECT_FALSE( lanes.resolve( "gelbooru.com" ).policy.user_agent.has_value() );
	EXPECT_FALSE( lanes.resolve( "unknown.test" ).policy.user_agent.has_value() );
}

static URLClassHost parseHost( const std::string_view json )
{
	simdjson::dom::parser parser {};
	return URLClassHost { parser.parse( simdjson::padded_string { json } ).value() };
}

TEST( URLClassHost, ReadsAndValidatesUserAgents )
{
	EXPECT_EQ( parseHost( R"({"host":"a.test","userAgent":"Example/1.0"})" ).m_user_agent, "Example/1.0" );
	EXPECT_FALSE( parseHost( R"({"host":"a.test"})" ).m_user_agent.has_value() );
	EXPECT_THROW( parseHost( R"({"host":"a.test","userAgent":""})" ), std::runtime_error );
	EXPECT_THROW( parseHost( R"({"host":"a.test","userAgent":"a\r\nX-Injected: 1"})" ), std::runtime_error );
}

TEST( URLClassHost, RejectsWildcardAliasesAndNonHostTargets )
{
	EXPECT_THROW( parseHost( R"({"host":"*.test","pointsTo":"b.test"})" ), std::runtime_error );
	EXPECT_THROW( parseHost( R"({"host":"a.test","pointsTo":"b.test/path"})" ), std::runtime_error );
}

TEST( URLClassHost, ValidatesRetryDelays )
{
	const auto host { parseHost( R"({"host":"a.test","retry":[{"code":404,"count":1,"wait":0.25}]})" ) };
	ASSERT_EQ( host.m_retry.size(), 1u );
	EXPECT_EQ( host.m_retry.front().m_wait, 0.25 );
	EXPECT_THROW( parseHost( R"({"host":"a.test","retry":[{"code":404,"count":1,"wait":-1}]})" ), std::runtime_error );
	EXPECT_THROW(
		parseHost( R"({"host":"a.test","retry":[{"code":404,"count":1,"wait":1e30}]})" ), std::runtime_error );
}

static RequestRate parseRate( const std::string_view json )
{
	simdjson::dom::parser parser {};
	return RequestRate { parser.parse( simdjson::padded_string { json } ).value() };
}

TEST( RequestRate, AcceptsAnInFlightLimitWithoutARate )
{
	const auto rate { parseRate( R"({"concurrency":3})" ) };
	EXPECT_FALSE( rate.m_requests.has_value() );
	EXPECT_FALSE( rate.m_seconds.has_value() );
	EXPECT_EQ( rate.m_concurrency, 3u );
}

TEST( RequestRate, RejectsIncompleteRates )
{
	EXPECT_THROW( parseRate( R"({"requests":2})" ), std::runtime_error );
	EXPECT_THROW( parseRate( R"({"seconds":2})" ), std::runtime_error );
	EXPECT_THROW( parseRate( R"({})" ), std::runtime_error );
	EXPECT_THROW( parseRate( R"({"concurrency":0})" ), std::runtime_error );
}

class HostLaneScheduling : public ::testing::Test
{
  protected:

	FetchHTTPFixture m_http {};
	std::shared_ptr< NetworkContext > m_network { std::make_shared< NetworkContext >() };
	folly::CPUThreadPoolExecutor m_pool { 1 };

	void SetUp() override
	{
		static const bool initialized {
			[]
			{
				folly::SingletonVault::singleton()->registrationComplete();
				return true;
			}()
		};
		(void)initialized;
	}

	void TearDown() override { m_network->shutdown(); }

	void useLocalPolicy( const HostLanePolicy policy )
	{
		m_network->setHostLanes( FetchHTTPFixture::loopbackLanes( policy ) );
	}

	NetworkContext::Response fetch( const std::string& path )
	{
		auto response_e { folly::coro::blockingWait( m_network->get( m_http.origin() + path ) ) };
		EXPECT_TRUE( response_e.has_value() ) << ( response_e.has_value() ? "" : response_e.error() );
		return std::move( response_e.value() );
	}

	folly::SemiFuture< std::expected< NetworkContext::Response, std::string > > startFetch( const std::string& path )
	{
		return folly::coro::co_withExecutor(
				   folly::getKeepAliveToken( m_pool ), m_network->get( m_http.origin() + path ) )
		    .start();
	}

	std::string sentUserAgent( std::optional< std::string > request_user_agent = std::nullopt, bool preserve = false )
	{
		NetworkContext::Request request { .url = m_http.origin() + "/user-agent", .preserve_user_agent = preserve };
		if ( request_user_agent ) request.headers.emplace_back( "User-Agent", std::move( *request_user_agent ) );

		auto response_e { folly::coro::blockingWait( m_network->request( std::move( request ) ) ) };
		if ( !response_e.has_value() ) throw std::runtime_error { response_e.error() };

		return folly::coro::blockingWait( fetch::readResponseText( response_e->body ) );
	}

	std::chrono::steady_clock::duration timeRequests( const std::string& path, const int count = 1 )
	{
		const auto started { std::chrono::steady_clock::now() };
		for ( int index {}; index < count; ++index )
		{
			const auto response { fetch( path ) };
			EXPECT_LT( response.status, 300 );
			response.body->cancel();
		}

		return std::chrono::steady_clock::now() - started;
	}
};

TEST_F( HostLaneScheduling, AllowsABurstThenWaitsForTheWindow )
{
	useLocalPolicy( HostLanePolicy { .rate = HostLaneRate { .requests = 2, .window = 1s } } );

	EXPECT_LT( timeRequests( "/small", 2 ), 500ms );
	EXPECT_GE( timeRequests( "/small" ), 700ms );
}

TEST_F( HostLaneScheduling, ReportsQueueChangesAndEffectiveRateLimits )
{
	useLocalPolicy( HostLanePolicy { .rate = HostLaneRate { .requests = 2, .window = 1s } } );
	const auto snapshots { std::make_shared< std::vector< Json::Value > >() };
	m_network->setStatsObserver(
		[ snapshots ]( std::string_view type, Json::Value data )
		{
			EXPECT_EQ( type, "downloader.stats" );
			snapshots->push_back( std::move( data ) );
		} );
	const auto response { fetch( "/small" ) };
	EXPECT_EQ( response.status, 200 );
	m_network->shutdown();
	m_network->setStatsObserver( {} );

	ASSERT_FALSE( snapshots->empty() );
	EXPECT_EQ( snapshots->front()[ "rate_limits" ][ "hosts" ][ "127.0.0.1" ][ "rate" ][ "requests" ].asInt(), 2 );
	const auto queued {
		std::ranges::find_if( *snapshots, []( const auto& stats ) { return stats[ "queued_requests" ].asInt() == 1; } )
	};
	ASSERT_NE( queued, snapshots->end() );
	const auto& lane { ( *queued )[ "host_lanes" ][ "127.0.0.1" ] };
	ASSERT_EQ( lane[ "waiting_request_ids" ].size(), 1u );
	const auto request { lane[ "waiting_request_ids" ][ 0 ] };
	EXPECT_EQ( lane[ "rate" ][ "window_seconds" ].asInt(), 1 );
	EXPECT_TRUE(
		std::ranges::any_of(
			*snapshots,
			[ &request ]( const auto& stats )
			{
				const auto& lane { stats[ "host_lanes" ][ "127.0.0.1" ] };
				return stats[ "queued_requests" ].asInt() == 0 && stats[ "active_requests" ].asInt() == 1
		            && lane[ "active_request_ids" ][ 0 ] == request;
			} ) );
	EXPECT_EQ( snapshots->back()[ "active_requests" ].asInt(), 0 );
	EXPECT_EQ( snapshots->back()[ "queued_requests" ].asInt(), 0 );
}

TEST_F( HostLaneScheduling, SendsTheDefaultUserAgentWhenNothingElseApplies )
{
	useLocalPolicy( HostLanePolicy {} );
	EXPECT_EQ( sentUserAgent(), "IDHANDownloader" );

	m_network->setDefaultUserAgent( "Tester/1.0" );
	EXPECT_EQ( sentUserAgent(), "Tester/1.0" );
}

TEST_F( HostLaneScheduling, RequestUserAgentReplacesTheManifestUserAgent )
{
	useLocalPolicy( HostLanePolicy { .user_agent = "Manifest/1.0" } );

	EXPECT_EQ( sentUserAgent(), "Manifest/1.0" );
	EXPECT_EQ( sentUserAgent( "Request/1.0" ), "Request/1.0" );
}

TEST_F( HostLaneScheduling, UsesConfiguredUserAgentUnlessTheRequestPreservesItsOwn )
{
	useLocalPolicy( HostLanePolicy { .user_agent = "Manifest/1.0" } );
	m_network->setUserAgentOverrides( { { "127.0.0.1", "Override/1.0" } } );

	EXPECT_EQ( sentUserAgent(), "Override/1.0" );
	EXPECT_EQ( sentUserAgent( "Request/1.0" ), "Override/1.0" );
	EXPECT_EQ( sentUserAgent( "RequiredApp/1.0", true ), "RequiredApp/1.0" );

	m_network->setUserAgentOverrides( {} );
	EXPECT_EQ( sentUserAgent(), "Manifest/1.0" );
}

TEST_F( HostLaneScheduling, SpreadSpacesRequestStarts )
{
	useLocalPolicy( HostLanePolicy { .rate = HostLaneRate { .requests = 4, .window = 1s, .spread = true } } );

	EXPECT_GE( timeRequests( "/small", 3 ), 450ms );
}

TEST_F( HostLaneScheduling, UnlimitedLanesStartImmediately )
{
	useLocalPolicy( HostLanePolicy {} );

	EXPECT_LT( timeRequests( "/small", 4 ), 1s );
}

TEST_F( HostLaneScheduling, RetriesOnlyTheConfiguredNumberOfTimesPerRequest )
{
	useLocalPolicy( HostLanePolicy { .retries = { { .code = 404, .count = 3 } } } );

	for ( const auto* expected : { "4", "8" } )
	{
		auto request { startFetch( "/missing" ) };
		const auto response { std::move( request ).get( 3s ) };
		ASSERT_TRUE( response.has_value() ) << response.error();
		EXPECT_EQ( response->status, 404 );
		EXPECT_EQ( folly::coro::blockingWait( fetch::readResponseText( response->body ) ), expected );
	}
}

TEST_F( HostLaneScheduling, ConfiguredRetriesDoNotReplayPostRequests )
{
	useLocalPolicy( HostLanePolicy { .retries = { { .code = 404, .count = 3 } } } );

	NetworkContext::Request request { .url = m_http.origin() + "/missing", .method = "POST" };
	const auto response { folly::coro::blockingWait( m_network->request( std::move( request ) ) ) };
	ASSERT_TRUE( response.has_value() ) << response.error();
	EXPECT_EQ( response->status, 404 );
	EXPECT_EQ( folly::coro::blockingWait( fetch::readResponseText( response->body ) ), "1" );
}

TEST_F( HostLaneScheduling, ConfiguredRetriesPauseTheWholeLaneAndHideIntermediateResponses )
{
	useLocalPolicy( HostLanePolicy { .concurrency = 2, .retries = { { .code = 404, .count = 1, .wait = 500ms } } } );

	auto missing { startFetch( "/missing-once" ) };
	std::this_thread::sleep_for( 100ms );
	EXPECT_GE( timeRequests( "/small" ), 300ms );

	const auto response { std::move( missing ).get( 3s ) };
	ASSERT_TRUE( response.has_value() ) << response.error();
	EXPECT_EQ( response->status, 200 );
	EXPECT_EQ( folly::coro::blockingWait( fetch::readResponseText( response->body ) ), "available" );
}

TEST_F( HostLaneScheduling, BacksOffExponentiallyWithoutRetryAfter )
{
	useLocalPolicy( HostLanePolicy {} );

	const auto elapsed { timeRequests( "/limited" ) };
	EXPECT_GE( elapsed, 2900ms );
	EXPECT_LT( elapsed, 6s );
}

TEST_F( HostLaneScheduling, FollowsRetryAfterSeconds )
{
	useLocalPolicy( HostLanePolicy {} );

	const auto elapsed { timeRequests( "/retry-after" ) };
	EXPECT_GE( elapsed, 1900ms );
	EXPECT_LT( elapsed, 4s );
}

TEST_F( HostLaneScheduling, FollowsRetryAfterDate )
{
	useLocalPolicy( HostLanePolicy {} );

	const auto elapsed { timeRequests( "/retry-date" ) };
	EXPECT_GE( elapsed, 1500ms );
	EXPECT_LT( elapsed, 5s );
}

TEST_F( HostLaneScheduling, PausesTheWholeLaneAfterARateLimit )
{
	useLocalPolicy( HostLanePolicy { .concurrency = 2 } );

	auto limited { startFetch( "/retry-after" ) };
	std::this_thread::sleep_for( 300ms );

	EXPECT_GE( timeRequests( "/small" ), 1500ms );

	const auto limited_e { std::move( limited ).get( 5s ) };
	ASSERT_TRUE( limited_e.has_value() ) << limited_e.error();
	EXPECT_EQ( limited_e.value().status, 200 );
}

TEST_F( HostLaneScheduling, ShutdownDefersANewRetryAfter )
{
	useLocalPolicy( HostLanePolicy {} );
	m_network->setDraining( true );

	auto request { startFetch( "/retry-after" ) };
	EXPECT_THROW( (void)std::move( request ).get( 5s ), network::RequestDeferred );

	const auto saved { m_network->snapshotHostLanes() };
	ASSERT_EQ( saved.size(), 1u );
	EXPECT_GT( saved[ 0 ][ "pausedUntil" ].asInt64(), 0 );
	EXPECT_EQ( saved[ 0 ][ "backoff" ].asInt64(), 1000 );
}

TEST_F( HostLaneScheduling, ShutdownDefersRequestsAndPreservesTheHostCooldown )
{
	useLocalPolicy( HostLanePolicy {} );

	const auto now {
		std::chrono::duration_cast< std::chrono::milliseconds >( std::chrono::system_clock::now().time_since_epoch() )
			.count()
	};
	Json::Value host { Json::objectValue };
	host[ "host" ] = "127.0.0.1";
	host[ "idleUntil" ] = Json::Int64 { now + 60000 };
	host[ "lastUsed" ] = Json::Int64 { now };
	host[ "pausedUntil" ] = Json::Int64 { now + 30000 };
	host[ "backoff" ] = Json::Int64 { 2000 };
	host[ "starts" ] = Json::Value { Json::arrayValue };
	Json::Value state { Json::arrayValue };
	state.append( std::move( host ) );

	m_network->restoreHostLanes( state );
	auto request { startFetch( "/small" ) };
	m_network->setDraining( true );

	EXPECT_THROW( (void)std::move( request ).get( 2s ), network::RequestDeferred );
	const auto saved { m_network->snapshotHostLanes() };
	ASSERT_EQ( saved.size(), 1u );
	EXPECT_NEAR( saved[ 0 ][ "pausedUntil" ].asInt64(), now + 30000, 50 );
	EXPECT_EQ( saved[ 0 ][ "backoff" ].asInt64(), 2000 );
}

TEST_F( HostLaneScheduling, ConcurrencyHoldsRequestsUntilATransferEnds )
{
	useLocalPolicy( HostLanePolicy {} );

	auto gated { fetch( "/gated" ) };
	auto release { startFetch( "/release" ) };
	std::this_thread::sleep_for( 200ms );
	EXPECT_FALSE( release.isReady() );

	gated.body->cancel();
	const auto release_e { std::move( release ).get( 3s ) };
	ASSERT_TRUE( release_e.has_value() ) << release_e.error();
	EXPECT_EQ( release_e.value().status, 204 );
}

} // namespace idhan::js::tests
