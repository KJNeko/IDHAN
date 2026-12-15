#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <gtest/gtest.h>

#include <thread>

#include "idhan/http/openapi/OpenAPIOperations.hpp"
#include "idhan/http/request/UploadPipeline.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"

namespace idhan::http::tests
{

namespace discovery_fixture
{

struct RouteMetadataLookalike
{
	proxygen::HTTPMethod method;
	AnnotationText path;
};

[[= RouteMetadataLookalike { proxygen::HTTPMethod::GET, "/unrelated" }]] inline void unrelated()
{}

[[= Endpoint { proxygen::HTTPMethod::GET, "/explicit" }]] inline void explicitEndpoint()
{}

[[= Get { "/shorthand" }]] inline void shorthandEndpoint()
{}

} // namespace discovery_fixture

TEST( RouteDiscovery, SelectsOnlyEndpointAnnotations )
{
	constexpr auto functions { std::define_static_array( reflectedRouteFunctions( ^^discovery_fixture ) ) };
	ASSERT_EQ( functions.size(), 2u );
	EXPECT_TRUE( std::ranges::contains( functions, ^^discovery_fixture::explicitEndpoint ) );
	EXPECT_TRUE( std::ranges::contains( functions, ^^discovery_fixture::shorthandEndpoint ) );
}

struct Limits
{
	[[ = Name { "limit" }, = Maximum { 7 }, = Minimum { -2 } ]] int count;
};

struct Payload
{
	std::string label;
	[[ = Name { "ids" }, = Minimum { -1 }, = Maximum { 3 } ]] std::optional< std::vector< std::vector< unsigned > > >
		values;
};

struct TestDependencies
{};

[[ = Post { "/items/{limit}" },
   = Validation< validation::PositiveInteger< int > > { "limit" } ]] static HTTPTask< EmptyResponse<> >
	postItems( TestDependencies&, RequestContext, Query< Limits >, JsonBody< Payload > )
{
	co_return EmptyResponse<> {};
}

[[ = Post { "/upload" }, = Input< RequestBody > { "application/octet-stream" } ]] static HTTPTask< EmptyResponse<> >
	upload( RequestContext )
{
	co_return EmptyResponse<> {};
}

TEST( RequestParameters, QueryBoundsUseWireNameInMessage )
{
	const auto decode = []( std::string text )
	{
		RequestParameters query;
		query.append( "limit", std::move( text ) );
		return decodeParameters< Limits >( query );
	};
	EXPECT_TRUE( decode( "-2" ).has_value() );
	EXPECT_TRUE( decode( "7" ).has_value() );
	const auto low_e { decode( "-3" ) };
	ASSERT_FALSE( low_e.has_value() );
	EXPECT_EQ( low_e.error().field, "limit" );
	EXPECT_EQ( low_e.error().message, "limit must be at least -2" );
	const auto high_e { decode( "8" ) };
	ASSERT_FALSE( high_e.has_value() );
	EXPECT_EQ( high_e.error().field, "limit" );
	EXPECT_EQ( high_e.error().message, "limit must be at most 7" );
}

TEST( RequestParameters, ReflectedRouteInstallsPathValidator )
{
	TestDependencies dependency;
	auto route { reflectedRoute< ^^postItems, std::meta::annotations_of( ^^postItems ).front() >( dependency ) };
	ASSERT_TRUE( route.metadata.parameters );
	EXPECT_EQ( route.metadata.parameters->query, std::vector< std::string > { "limit" } );
	ASSERT_EQ( route.metadata.path_parameters.size(), 1u );
	const auto& validate { route.metadata.path_parameters.front().validate };
	ASSERT_TRUE( validate );
	EXPECT_TRUE( validate( "1" ).has_value() );
	const auto zero_e { validate( "0" ) };
	ASSERT_FALSE( zero_e.has_value() );
	EXPECT_EQ( zero_e.error().field, "limit" );
	EXPECT_EQ( zero_e.error().message, "must be a positive integer" );
}

TEST( RequestParameters, RawBodyDoesNotDeclareJsonFields )
{
	TestDependencies dependency;
	auto route { reflectedRoute< ^^upload, std::meta::annotations_of( ^^upload ).front() >( dependency ) };
	ASSERT_TRUE( route.metadata.parameters );
	EXPECT_TRUE( route.metadata.parameters->json.empty() );
}

TEST( RequestParameters, JsonBoundsApplyToEveryPresentElement )
{
	const auto decode = []( const std::string& text )
	{
		simdjson::dom::parser parser;
		return decodeJson< Payload >( parser.parse( text ).value(), "/payload" );
	};
	EXPECT_TRUE( decode( R"({"label":"x"})" ).has_value() );
	EXPECT_TRUE( decode( R"({"label":"x","ids":null})" ).has_value() );
	EXPECT_TRUE( decode( R"({"label":"x","ids":[]})" ).has_value() );
	EXPECT_TRUE( decode( R"({"label":"x","ids":[[],[0,3]]})" ).has_value() );
	const auto invalid_e { decode( R"({"label":"x","ids":[[0],[3,4]]})" ) };
	ASSERT_FALSE( invalid_e.has_value() );
	EXPECT_EQ( invalid_e.error().field, "/payload/ids" );
	EXPECT_EQ( invalid_e.error().message, "/payload/ids must be at most 3" );
}

TEST( RequestParameters, ReflectedJsonBodyAcceptsUnknownFields )
{
	runtime::DrainRegistry work;
	ParameterRules rules;
	rules.json = jsonParameterRules< Payload >();
	const auto decode = [ &work, &rules ]( const std::string_view text )
	{
		proxygen::HTTPMessage message;
		message.setMethod( proxygen::HTTPMethod::POST );
		message.setURL( "/items/2" );
		auto registration { work.admit() };
		RequestContext context {
			{},
			std::move( message ),
			{},
			folly::IOBuf::copyBuffer( text.data(), text.size() ),
			std::move( *registration )
		};
		context.setParameterRules( &rules );
		return decodeRequestArgument< JsonBody< Payload > >( context );
	};

	const auto valid_e { decode( R"({"label":"item","ids":[[2]],"unexpected":true})" ) };
	ASSERT_TRUE( valid_e.has_value() );
	const auto& valid { valid_e.value().value };
	EXPECT_EQ( valid.label, "item" );
	ASSERT_TRUE( valid.values.has_value() );
	const std::vector< std::vector< unsigned > > expected { { 2 } };
	EXPECT_EQ( valid.values.value(), expected );
}

struct QueryDefaults
{
	int page { 3 };
	std::vector< int > ids { 7 };
	possiblyMissing< int > limit;
	std::optional< int > offset;
};

TEST( RequestParameters, QueryDefaultsAndDuplicates )
{
	RequestParameters parameters;
	const auto defaults { decodeParameters< QueryDefaults >( parameters ) };
	ASSERT_TRUE( defaults );
	EXPECT_EQ( defaults->page, 3 );
	EXPECT_EQ( defaults->ids, std::vector< int > { 7 } );
	EXPECT_FALSE( defaults->limit );
	EXPECT_FALSE( defaults->offset );

	parameters.append( "ids", "4" );
	parameters.append( "ids", "5" );
	parameters.append( "limit", "2" );
	const auto supplied { decodeParameters< QueryDefaults >( parameters ) };
	ASSERT_TRUE( supplied );
	EXPECT_EQ( supplied->ids, ( std::vector< int > { 4, 5 } ) );
	EXPECT_EQ( supplied->limit.value(), 2 );

	parameters.append( "limit", "6" );
	EXPECT_FALSE( parameters.scalar< int >( "limit" ) );
	EXPECT_FALSE( parameters.optional< int >( "limit" ) );
	EXPECT_FALSE( decodeParameters< QueryDefaults >( parameters ) );
}

TEST( RequestParameters, QueryBindingExcludesPathCaptures )
{
	RequestParameters path;
	path.append( "limit", "8" );
	RequestParameters empty;
	empty.appendPathParameters( path );
	EXPECT_FALSE( decodeParameters< Limits >( empty ) );
	EXPECT_EQ( empty.scalar< int >( "limit" ).value(), 8 );

	auto query { RequestParameters::parseQuery( "limit=%32" ).value() };
	query.appendPathParameters( path );
	EXPECT_FALSE( query.scalar< int >( "limit" ) );
	runtime::DrainRegistry work;
	auto registration { work.admit() };
	RequestContext context {
		{}, proxygen::HTTPMessage {}, std::move( query ), folly::IOBuf::create( 0 ), std::move( *registration )
	};
	const auto decoded { decodeRequestArgument< Query< Limits > >( context ) };
	ASSERT_TRUE( decoded );
	EXPECT_EQ( decoded->value.count, 2 );
}

struct RepeatedBounds
{
	[[ = Minimum { 2 }, = Minimum { 1 }, = Maximum { 4 }, = Maximum { 5 } ]] int first;
	[[ = Minimum { 1 }, = Minimum { 2 }, = Maximum { 5 }, = Maximum { 4 } ]] int second;
};

static_assert(
	[] consteval
	{
		std::vector< OpenAPIComponent > components;
		constexpr std::string_view expected { R"({"type":"integer","minimum":2,"maximum":4})" };
		if ( openAPIFieldSchema< ^^RepeatedBounds::first, SchemaDirection::input >( components ) != expected )
			return false;
		if ( openAPIFieldSchema< ^^RepeatedBounds::second, SchemaDirection::input >( components ) != expected )
			return false;

		std::flat_map< std::string, std::string > parameters;
		openAPIQueryParameters< QueryDefaults >( components, parameters );
		return parameters.at( "query:page" ).contains( R"("required":false)" );
	}() );

TEST( RequestParameters, JsonVariantUsesFirstMatchingAlternative )
{
	using Value = std::variant< int, long, std::string >;
	simdjson::dom::parser parser;
	const auto decode = [ &parser ]( const std::string& text )
	{ return decodeJson< Value >( parser.parse( text ).value() ); };
	EXPECT_EQ( decode( "4" ).value().index(), 0u );
	EXPECT_EQ( decode( R"("text")" ).value().index(), 2u );
	EXPECT_FALSE( decode( "true" ) );
}

static std::thread::id request_thread;

struct DecodeProbe
{
	std::string label;
	bool on_worker { std::this_thread::get_id() != request_thread };
};

[[= Post { "/probe" }]] static HTTPTask< EmptyResponse<> > probeDecode( JsonBody< DecodeProbe > body )
{
	EXPECT_EQ( body.value.label, "item" );
	EXPECT_TRUE( body.value.on_worker );
	co_return EmptyResponse<> {};
}

TEST( RequestParameters, ReflectedRouteReadsSpilledJson )
{
	folly::SingletonVault::singleton()->registrationComplete();
	request_thread = std::this_thread::get_id();
	UploadPipeline pipeline { std::filesystem::temp_directory_path() };
	const std::string text { R"({"label":"item"})" + std::string( request_memory_limit, ' ' ) };
	folly::coro::blockingWait( pipeline.append( folly::IOBuf::copyBuffer( text ) ) );
	auto body { folly::coro::blockingWait( pipeline.finish() ) };
	ASSERT_TRUE( std::holds_alternative< TemporaryUpload >( body ) );

	TestDependencies dependency;
	auto route { reflectedRoute< ^^probeDecode, std::meta::annotations_of( ^^probeDecode ).front() >( dependency ) };
	runtime::DrainRegistry work;
	auto registration { work.admit() };
	RequestContext context { {}, proxygen::HTTPMessage {}, {}, std::move( body ), std::move( *registration ) };
	auto response { folly::coro::blockingWait( route.invoke( std::move( context ) ) ) };
	EXPECT_EQ( response.message.getStatusCode(), EmptyResponse<>::status );
}

TEST( ReflectedResponses, HeadersOnlyApplyOnSuccess )
{
	JsonResponse< std::string > valid { "ok" };
	valid.headers.add( "X-Test", "present" );
	auto success { serializeResponse( std::move( valid ) ) };
	EXPECT_TRUE( success.message.getHeaders().exists( "X-Test" ) );

	JsonResponse< std::string > invalid { "\xff" };
	invalid.headers.add( "X-Test", "absent" );
	auto failure { serializeResponse( std::move( invalid ) ) };
	EXPECT_EQ( failure.message.getStatusCode(), 500 );
	EXPECT_FALSE( failure.message.getHeaders().exists( "X-Test" ) );
}

} // namespace idhan::http::tests
