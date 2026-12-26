#include <gtest/gtest.h>
#include <idhan/downloader/RedactingLogger.hpp>
#include <idhan/downloader/SensitiveQuery.hpp>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Weffc++"
#include <spdlog/sinks/ringbuffer_sink.h>
#pragma GCC diagnostic pop

#include <array>
#include <memory>
#include <string>

namespace idhan::downloader::tests
{

static void registerTestSecrets()
{
	const std::array< std::string, 2 > names { { "redaction_test_key", "redaction_test_user" } };
	addSensitiveQueryParameters( names );
}

TEST( DownloaderRedaction, MarksSensitiveQueryValuesInPlace )
{
	registerTestSecrets();

	EXPECT_EQ(
		redactUrls(
			"GET https://example.com/api?page=1&redaction_test_key=secret&redaction_test_user=42 returned HTTP 403" ),
		"GET https://example.com/api?page=1&redaction_test_key=<redacted>&redaction_test_user=<redacted> returned HTTP 403" );
}

TEST( DownloaderRedaction, KeepsTheSpellingOfUrlsWithNothingToRedact )
{
	registerTestSecrets();

	const std::string message {
		"GET https://www.pixiv.net/touch/ajax/illust/details?illust_id=83575754 returned HTTP 403"
	};
	EXPECT_FALSE( redactUrls( message ).has_value() );
}

TEST( DownloaderRedaction, MarksCredentialsAndFragments )
{
	EXPECT_EQ(
		redactUrls( "fetching https://user:password@example.com/file/abc#decryption-key now" ),
		"fetching https://<redacted>@example.com/file/abc#<redacted> now" );
}

TEST( DownloaderRedaction, RedactsEveryUrlInTheText )
{
	registerTestSecrets();

	EXPECT_EQ(
		redactUrls( "https://a.example/?redaction_test_key=1 -> \"https://b.example/#frag\"" ),
		"https://a.example/?redaction_test_key=<redacted> -> \"https://b.example/#<redacted>\"" );
}

TEST( DownloaderRedaction, LoggerRedactsBeforeRawSinks )
{
	registerTestSecrets();

	const auto ring { std::make_shared< spdlog::sinks::ringbuffer_sink_mt >( 4 ) };
	RedactingLogger logger { "redaction-test", ring };

	logger.warn( "failed: https://example.com/?redaction_test_key=secret" );

	const auto entries { ring->last_raw() };
	ASSERT_EQ( entries.size(), 1u );
	EXPECT_EQ(
		std::string( entries.front().payload.data(), entries.front().payload.size() ),
		"failed: https://example.com/?redaction_test_key=<redacted>" );
}

} // namespace idhan::downloader::tests
