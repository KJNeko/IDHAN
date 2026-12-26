#include <gtest/gtest.h>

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
	EXPECT_EQ( invalid_e.error().field, "/payload" );
	EXPECT_EQ( invalid_e.error().message, "/payload has an invalid JSON value" );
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

} // namespace idhan::http::tests
