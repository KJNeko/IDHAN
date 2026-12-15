#include <gtest/gtest.h>
#include <idhan/downloader/ParserRegistry.hpp>
#include <idhan/downloader/URLIdentity.hpp>
#include <idhan/downloader/url/Url.hpp>

#include <ostream>
#include <string>
#include <vector>

namespace idhan::downloader::tests
{

struct URLCase
{
	const char* name;
	const char* url;
	const char* url_class;
	const char* pattern;
	const char* generator;
	const char* capture;
	const char* value;
};

void PrintTo( const URLCase& test, std::ostream* output )
{
	*output << test.url;
}

class DownloaderURLMatch : public testing::TestWithParam< URLCase >
{};

ParserRegistry& sharedRegistry()
{
	static ParserRegistry registry { IDHAN_TEST_PARSER_DIR };
	return registry;
}

TEST( DownloaderGeneratorSites, ListsOnlySitesInClassesThatRouteToTheGenerator )
{
	const ParserRegistry registry { IDHAN_TEST_PARSER_DIR };
	EXPECT_EQ( registry.sitesFor( "gelbooru", "search" ), ( std::vector< std::string > { "https://gelbooru.com" } ) );
	EXPECT_TRUE( registry.sitesFor( "gelbooru", "unknown" ).empty() );
}

TEST( DownloaderGeneratorSites, ListsBothLearnedHyShareOrigins )
{
	ParserRegistry registry { IDHAN_TEST_PARSER_DIR };
	EXPECT_TRUE( registry.sitesFor( "hyshare", "post" ).empty() );
	const auto first_e { ada::parse< ada::url_aggregator >( "https://hyshare.example.com" ) };
	ASSERT_TRUE( first_e.has_value() );
	const auto& first { first_e.value() };
	const auto second_e { ada::parse< ada::url_aggregator >( "http://hyshare.other.com:8080" ) };
	ASSERT_TRUE( second_e.has_value() );
	const auto& second { second_e.value() };

	EXPECT_TRUE( registry.learnHost( "hyshare", first, "hyshare" ).has_value() );
	EXPECT_TRUE( registry.learnHost( "hyshare", second, "hyshare" ).has_value() );
	const std::vector< std::string > sites { "http://hyshare.other.com:8080", "https://hyshare.example.com" };
	EXPECT_EQ( registry.sitesFor( "hyshare", "post" ), sites );
	EXPECT_EQ( registry.sitesFor( "hyshare", "gallery" ), sites );
	EXPECT_EQ( registry.sitesFor( "pixiv", "post" ), ( std::vector< std::string > { "https://www.pixiv.net" } ) );
}

TEST( DownloaderURLIdentity, UsesGelbooruImageAliasOnlyForComparison )
{
	const auto image { sharedRegistry().tryParseUrl( "https://img2.gelbooru.com/images/path/image.jpg?id=42" ) };
	ASSERT_TRUE( image );
	EXPECT_EQ( image->match.identity.normalized, "https://img2.gelbooru.com/images/path/image.jpg?id=42" );
	EXPECT_EQ( image->match.identity.canonical_url, "https://img4.gelbooru.com/images/path/image.jpg?id=42" );
}

TEST( DownloaderURLIdentity, CanonicalizesGelbooruPostsAndPreservesSearchTags )
{
	auto& registry { sharedRegistry() };
	const auto post { registry.tryParseUrl( "https://gelbooru.com/index.php?tags=wolf&s=view&page=post&id=42" ) };
	ASSERT_TRUE( post );
	EXPECT_EQ( post->match.identity.normalized, "https://gelbooru.com/index.php?id=42&page=post&s=view&tags=wolf" );
	EXPECT_EQ( post->match.identity.canonical_url, "https://gelbooru.com/index.php?id=42&page=post&s=view" );
	const auto reparsed { registry.tryParseUrl( post->match.identity.canonical_url ) };
	ASSERT_TRUE( reparsed );
	EXPECT_EQ( reparsed->match.url_class, post->match.url_class );
	EXPECT_EQ( reparsed->match.pattern, post->match.pattern );
	EXPECT_EQ( reparsed->match.generator, post->match.generator );
	EXPECT_EQ( reparsed->match.captures, post->match.captures );
	EXPECT_EQ( reparsed->match.identity.canonical_url, post->match.identity.canonical_url );

	const auto search { registry.tryParseUrl( "https://gelbooru.com/index.php?tags=wolf&s=list&page=post" ) };
	ASSERT_TRUE( search );
	EXPECT_EQ( search->match.identity.canonical_url, "https://gelbooru.com/index.php?page=post&s=list&tags=wolf" );
}

TEST( DownloaderURLIdentity, SortsRepeatedParametersStablyAndKeepsTheFragment )
{
	const auto url_e { ada::parse< ada::url_aggregator >( "https://example.test/p?b=1&a=2&a=1#key" ) };
	ASSERT_TRUE( url_e.has_value() );
	const auto normalized { normalizeQuery( url_e.value(), true ) };
	EXPECT_EQ( normalized.get_href(), "https://example.test/p?a=2&a=1&b=1#key" );
}

TEST( DownloaderURLIdentity, RecognizesE621HashUrlsWithoutSelectingASearchGenerator )
{
	const auto match {
		sharedRegistry().tryParseUrl( "https://e621.net/posts?tags=wolf&md5=052c18dfb96e6115a05a973b71f0527d" )
	};
	ASSERT_TRUE( match );
	EXPECT_EQ( match->match.pattern, "Post Hash" );
	EXPECT_FALSE( match->match.generator );
	EXPECT_EQ( match->match.identity.canonical_url, "https://e621.net/posts?md5=052c18dfb96e6115a05a973b71f0527d" );
}

TEST( DownloaderURLIdentity, AppliesMatchedPatternRulesWithoutSortingAnOrderSensitiveQuery )
{
	simdjson::dom::parser parser;
	URLClass url_class {
		parser
			.parse( R"json(
		{"id":"fixture","version":1,"hosts":["fixture.test"],"sortQueryParameters":false,"compareFragment":false,
		 "url_patterns":[{"name":"Post","removeQuery":["ignored"],"patterns":[
			{"pathname":"/view","query":{"id":":id"},"optionalQueryParameters":["view","ignored"]}
		 ]}]}
	)json"_padded )
			.value()
	};
	const auto original { parseUrl( "https://fixture.test/view?view=b&other=1&id=42&ignored=yes&view=a#panel" ) };
	ASSERT_TRUE( original );
	const auto match { url_class.tryMatch( *original ) };
	ASSERT_TRUE( match );
	EXPECT_EQ( match->identity.normalized, original->get_href() );
	EXPECT_EQ( match->identity.canonical_url, "https://fixture.test/view?view=b&id=42&view=a" );

	const auto without_optional { parseUrl( "https://fixture.test/view?id=42" ) };
	ASSERT_TRUE( without_optional );
	EXPECT_TRUE( url_class.tryMatch( *without_optional ) );
}

TEST( DownloaderURLIdentity, RejectsRulesThatRemoveRequiredParameters )
{
	simdjson::dom::parser parser;
	const auto definition {
		parser
			.parse( R"json(
		{"id":"invalid","version":1,"hosts":["fixture.test"],
		 "url_patterns":[{"name":"Post","removeQuery":["id"],"patterns":[{"query":{"id":":id"}}]}]}
	)json"_padded )
			.value()
	};
	EXPECT_THROW( (void)URLClass { definition }, std::invalid_argument );
}

TEST( DownloaderURLIdentity, RemovesDiscordSignaturesOnlyFromTheCanonicalUrl )
{
	const auto request {
		parseUrl( "https://cdn.discordapp.com/attachments/1/2/file.png?hm=signed&x=1&ex=expiry#preview" )
	};
	ASSERT_TRUE( request );
	const auto identity { sharedRegistry().identify( *request ) };
	EXPECT_EQ( request->get_search(), "?hm=signed&x=1&ex=expiry" );
	EXPECT_EQ( identity.canonical_url, "https://cdn.discordapp.com/attachments/1/2/file.png?x=1#preview" );
}

TEST( DownloaderURLIdentity, AcceptsHostlessUrlsAndPreservesUnknownParameters )
{
	for ( const std::string_view scheme_url : { "file:///tmp/example", "mailto:person@example.test" } )
	{
		const auto parsed { parseUrl( scheme_url ) };
		ASSERT_TRUE( parsed );
		EXPECT_TRUE( parsed->get_hostname().empty() );
		EXPECT_EQ( sharedRegistry().identify( *parsed ).canonical_url, scheme_url );
	}

	const auto magnet { parseUrl( "magnet:?xt=urn:example&name=example#details" ) };
	ASSERT_TRUE( magnet );
	EXPECT_EQ( sharedRegistry().identify( *magnet ).canonical_url, "magnet:?name=example&xt=urn:example#details" );
}

void checkMatch( ParserRegistry& registry, const URLCase& test )
{
	SCOPED_TRACE( test.url );
	const auto match { registry.tryParseUrl( test.url ) };
	ASSERT_TRUE( match.has_value() );
	EXPECT_EQ( match->match.url_class, test.url_class );
	EXPECT_EQ( match->match.pattern, test.pattern );
	ASSERT_TRUE( match->match.generator.has_value() );
	EXPECT_EQ( match->match.generator.value(), test.generator );
	const auto capture { match->match.captures.find( test.capture ) };
	ASSERT_NE( capture, match->match.captures.end() );
	EXPECT_EQ( capture->second, test.value );
}

TEST_P( DownloaderURLMatch, Isolated )
{
	ParserRegistry registry { IDHAN_TEST_PARSER_DIR };
	checkMatch( registry, GetParam() );
}

TEST_P( DownloaderURLMatch, Shared )
{
	checkMatch( sharedRegistry(), GetParam() );
}

INSTANTIATE_TEST_SUITE_P(
	Premade,
	DownloaderURLMatch,
	testing::Values(
		URLCase {
			"GelbooruPost",
			"https://gelbooru.com/index.php?page=post&s=view&id=123",
			"gelbooru",
			"Post",
			"post",
			"id",
			"123" },
		URLCase {
			"GelbooruSearch",
			"https://gelbooru.com/index.php?tags=wolf&s=list&page=post",
			"gelbooru",
			"Tag search",
			"search",
			"tags",
			"wolf" },
		URLCase { "E621Post", "https://e621.net/posts/123?q=wolf", "e621", "Post", "post", "id", "123" },
		URLCase { "E621Search", "https://e621.net/posts?tags=wolf", "e621", "Tag search", "search", "tags", "wolf" },
		URLCase {
			"E621PostPreview",
			"https://static1.e621.net/data/preview/61/ce/61cebe17f99f37ea9288b0f922abc46c.jpg",
			"e621-files",
			"Post Preview",
			"preview",
			"md5",
			"61cebe17f99f37ea9288b0f922abc46c" },
		URLCase { "PixivArtwork", "https://www.pixiv.net/artworks/123", "pixiv", "Artwork", "post", "id", "123" },
		URLCase {
			"PixivLocalizedArtwork",
			"https://www.pixiv.net/en/artworks/123",
			"pixiv",
			"Artwork",
			"post",
			"locale",
			"en" },
		URLCase {
			"PixivCreator",
			"https://www.pixiv.net/en/users/123/illustrations",
			"pixiv",
			"Creator",
			"user",
			"id",
			"123" },
		URLCase {
			"PawchivePost",
			"https://pawchive.pw/patreon/user/123/post/456",
			"pawchive",
			"Post",
			"post",
			"id",
			"456" },
		URLCase {
			"KemonoCreator",
			"https://kemono.su/patreon/user/123",
			"pawchive",
			"Creator",
			"creator",
			"creator",
			"123" },
		URLCase {
			"MegaFile",
			"https://mega.nz/file/example#examplekey",
			"mega",
			"Shared file or folder",
			"shared",
			"id",
			"example" },
		URLCase {
			"MegaFolder",
			"https://mega.nz/folder/example#examplekey",
			"mega",
			"Shared file or folder",
			"shared",
			"id",
			"example" } ),
	[]( const testing::TestParamInfo< URLCase >& info ) { return std::string { info.param.name }; } );

struct RejectedURL
{
	const char* name;
	const char* url;
};

void PrintTo( const RejectedURL& test, std::ostream* output )
{
	*output << test.url;
}

class DownloaderURLReject : public testing::TestWithParam< RejectedURL >
{};

void checkRejected( ParserRegistry& registry, const RejectedURL& test )
{
	SCOPED_TRACE( test.url );
	EXPECT_FALSE( registry.tryParseUrl( test.url ).has_value() );
}

TEST_P( DownloaderURLReject, Isolated )
{
	ParserRegistry registry { IDHAN_TEST_PARSER_DIR };
	checkRejected( registry, GetParam() );
}

TEST_P( DownloaderURLReject, Shared )
{
	checkRejected( sharedRegistry(), GetParam() );
}

INSTANTIATE_TEST_SUITE_P(
	Premade,
	DownloaderURLReject,
	testing::Values(
		RejectedURL { "InvalidURL", "not a url" },
		RejectedURL { "UnknownHost", "https://example.com/posts/123" },
		RejectedURL { "E621ExtraPath", "https://e621.net/posts/123/extra" },
		RejectedURL { "GelbooruMissingID", "https://gelbooru.com/index.php?page=post&s=view" },
		RejectedURL { "PixivInvalidLocale", "https://www.pixiv.net/english/artworks/123" } ),
	[]( const testing::TestParamInfo< RejectedURL >& info ) { return std::string { info.param.name }; } );

} // namespace idhan::downloader::tests
