#include <gtest/gtest.h>
#include <idhan/downloader/BrowserCookies.hpp>
#include <idhan/downloader/HttpUrl.hpp>

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace idhan::downloader::tests
{

static constexpr std::int64_t now { 1'796'000'000 };

static std::optional< BrowserCookieUpdate > parse( const std::string_view header, const std::string_view url )
{
	return parseSetCookie( header, *tryParseHttpUrl( url ), now );
}

TEST( DownloaderCookies, ParsesRefreshedSessionCookie )
{
	const auto update { parse(
		"PHPSESSID=123_abc; expires=Tue, 05 Jan 2027 10:00:00 GMT; Max-Age=2592000; path=/; domain=.pixiv.net; "
		"secure; HttpOnly",
		"https://www.pixiv.net/ajax/user/1" ) };

	ASSERT_TRUE( update.has_value() );
	EXPECT_EQ( update->name, "PHPSESSID" );
	EXPECT_EQ( update->value, "123_abc" );
	EXPECT_EQ( update->domain, "pixiv.net" );
	EXPECT_FALSE( update->host_only );
	EXPECT_EQ( update->path, "/" );
	EXPECT_EQ( update->expires, now + 2592000 );
}

TEST( DownloaderCookies, ReadsExpiresWithoutMaxAge )
{
	const auto update { parse( "a=b; Expires=Wed, 21 Oct 2037 07:28:00 GMT", "https://example.com/" ) };

	ASSERT_TRUE( update.has_value() );
	EXPECT_EQ( update->value, "b" );
	EXPECT_EQ( update->expires, 2139722880 );
}

TEST( DownloaderCookies, DefaultsToHostOnlyAndRequestDirectory )
{
	const auto update { parse( "token=value", "https://WWW.Example.com/users/12/works" ) };

	ASSERT_TRUE( update.has_value() );
	EXPECT_TRUE( update->host_only );
	EXPECT_EQ( update->domain, "www.example.com" );
	EXPECT_EQ( update->path, "/users/12" );
	EXPECT_FALSE( update->expires.has_value() );
}

TEST( DownloaderCookies, ExpiredCookiesBecomeDeletions )
{
	const auto past { parse( "a=b; Expires=Wed, 21 Oct 2015 07:28:00 GMT", "https://example.com/" ) };
	ASSERT_TRUE( past.has_value() );
	EXPECT_FALSE( past->value.has_value() );

	const auto zero { parse( "a=b; Max-Age=0; Expires=Wed, 21 Oct 2037 07:28:00 GMT", "https://example.com/" ) };
	ASSERT_TRUE( zero.has_value() );
	EXPECT_FALSE( zero->value.has_value() );
}

TEST( DownloaderCookies, RejectsForeignAndMalformedCookies )
{
	EXPECT_FALSE( parse( "a=b; Domain=example.com", "https://www.pixiv.net/" ).has_value() );
	EXPECT_FALSE( parse( "a=b; Domain=net", "https://www.pixiv.net/" ).has_value() );
	EXPECT_FALSE( parse( "a=b; Domain=0.1", "https://10.0.0.1/" ).has_value() );
	EXPECT_FALSE( parse( "no-separator", "https://example.com/" ).has_value() );
	EXPECT_FALSE( parse( "=value", "https://example.com/" ).has_value() );
}

TEST( DownloaderCookies, ApplyReportsOnlyChanges )
{
	BrowserCookies cookies {
		"https://www.pixiv.net", { { "PHPSESSID", "old", "pixiv.net", "/", false, now + 60 } }, {}
	};

	BrowserCookieUpdate same { "PHPSESSID", "old", "pixiv.net", "/", false, now + 60 };
	EXPECT_TRUE( cookies.apply( { same } ).empty() );

	BrowserCookieUpdate renewed { "PHPSESSID", "new", "pixiv.net", "/", false, now + 3600 };
	EXPECT_EQ( cookies.apply( { renewed } ).size(), 1 );
	EXPECT_EQ( cookies.header( "/ajax", now ), "PHPSESSID=new" );

	BrowserCookieUpdate removed { "PHPSESSID", std::nullopt, "pixiv.net", "/", false, std::nullopt };
	EXPECT_EQ( cookies.apply( { removed } ).size(), 1 );
	EXPECT_EQ( cookies.header( "/ajax", now ), "" );
}

TEST( DownloaderCookies, UpdatesOnlyTheMatchingDomain )
{
	BrowserCookies cookies {
		"https://www.example.com",
		{ { "id", "host", "www.example.com", "/", true, std::nullopt },
		  { "id", "parent", "example.com", "/", false, std::nullopt } },
		{}
	};

	BrowserCookieUpdate parent { "id", "renewed", "example.com", "/", false, std::nullopt };
	EXPECT_EQ( cookies.apply( { parent } ).size(), 1 );
	EXPECT_EQ( cookies.header( "/", now ), "id=host; id=renewed" );

	parent.value.reset();
	EXPECT_EQ( cookies.apply( { parent } ).size(), 1 );
	EXPECT_EQ( cookies.header( "/", now ), "id=host" );
}

TEST( DownloaderCookies, ReportsHostOnlyChangesWithoutDuplicatingTheCookie )
{
	BrowserCookies cookies { "https://example.com", { { "id", "one", "example.com", "/", true, std::nullopt } }, {} };

	const BrowserCookieUpdate shared { "id", "one", "example.com", "/", false, std::nullopt };
	EXPECT_EQ( cookies.apply( { shared } ).size(), 1 );
	EXPECT_TRUE( cookies.apply( { shared } ).empty() );
	EXPECT_EQ( cookies.header( "/", now ), "id=one" );
}

} // namespace idhan::downloader::tests
