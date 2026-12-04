#include "SessionRequests.hpp"

#include <folly/OperationCancelled.h>
#include <folly/Range.h>
#include <folly/ScopeGuard.h>
#include <folly/coro/CurrentExecutor.h>

#include <ada.h>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

#include "ParserHost.hpp"
#include "idhan/downloader/bindings/fetch/BufferedResponse.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::downloader
{

using Network = network::NetworkContext;

static constexpr std::string_view header_token_characters {
	"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'*+-.^`_|~"
};
static constexpr std::array< long, 5 > redirect_statuses { { 301, 302, 303, 307, 308 } };
static constexpr unsigned max_redirects { 10 };

ada::url_aggregator parseHttpUrl( const std::string_view url, const ada::url_aggregator* base )
{
	auto parsed_e { ada::parse< ada::url_aggregator >( url, base ) };
	if ( !parsed_e.has_value() ) throw std::invalid_argument { "Invalid URL" };

	auto& parsed { parsed_e.value() };
	const bool http { parsed.get_protocol() == "https:" || parsed.get_protocol() == "http:" };
	if ( !http ) throw std::invalid_argument { "Expected an HTTP or HTTPS URL" };

	return std::move( parsed );
}

static void checkStatus( const long status )
{
	const bool successful { status >= 200 && status < 300 };
	if ( !successful ) throw std::runtime_error { "HTTP " + std::to_string( status ) };
}

void addHeader( Network::Request& request, std::string name, std::string value )
{
	const bool valid_name { !name.empty() && name.find_first_not_of( header_token_characters ) == std::string::npos };
	if ( !valid_name ) throw std::invalid_argument { "Invalid HTTP header name" };

	const bool invalid_value { std::ranges::any_of(
		value,
		[]( const unsigned char character ) { return ( character < 32 && character != '\t' ) || character == 127; } ) };
	if ( invalid_value ) throw std::invalid_argument { "Invalid HTTP header value" };

	request.headers.emplace_back( std::move( name ), std::move( value ) );
}

static folly::coro::Task< Network::Response > sendFollowingRedirects(
	std::shared_ptr< Network > network,
	Network::Request request,
	std::string user_agent )
{
	if ( !request.hasHeader( "User-Agent" ) ) addHeader( request, "User-Agent", user_agent );

	for ( unsigned redirects {};; ++redirects )
	{
		auto response_e { co_await network->request( request ) };
		if ( !response_e.has_value() ) throw std::runtime_error { response_e.error() };

		auto& response { response_e.value() };
		if ( !std::ranges::contains( redirect_statuses, response.status ) ) co_return std::move( response );

		const auto location { std::ranges::find_if(
			response.headers,
			[]( const auto& header )
			{
				return std::ranges::equal(
					header.first, std::string_view { "Location" }, folly::AsciiCaseInsensitive {} );
			} ) };
		if ( location == response.headers.end() ) co_return std::move( response );

		response.body->cancel();
		if ( redirects == max_redirects ) throw std::runtime_error { "Too many HTTP redirects" };

		const auto current { parseHttpUrl( response.url ) };
		const auto target { parseHttpUrl( location->second, &current ) };
		if ( current.get_origin() != target.get_origin() )
		{
			request.headers.clear();
			addHeader( request, "User-Agent", user_agent );
		}

		request.url = target.get_href();
	}
}

folly::coro::Task< TextResponse > requestText(
	std::shared_ptr< network::NetworkContext > network,
	Network::Request request,
	std::string user_agent,
	const bool allow_errors )
{
	auto response {
		co_await sendFollowingRedirects( std::move( network ), std::move( request ), std::move( user_agent ) )
	};
	auto cancel { folly::makeGuard( [ &response ] { response.body->cancel(); } ) };
	if ( !allow_errors ) checkStatus( response.status );

	cancel.dismiss();
	auto text { co_await js::fetch::readResponseText( response.body ) };
	co_return TextResponse { std::move( response ), std::move( text ) };
}

folly::coro::Task< std::shared_ptr< network::ResponseBody > > openResponseBody(
	std::shared_ptr< network::NetworkContext > network,
	Network::Request request,
	std::string user_agent )
{
	auto response {
		co_await sendFollowingRedirects( std::move( network ), std::move( request ), std::move( user_agent ) )
	};
	auto cancel { folly::makeGuard( [ &response ] { response.body->cancel(); } ) };
	checkStatus( response.status );

	cancel.dismiss();
	co_return std::move( response.body );
}

folly::coro::Task< std::shared_ptr< js::Blob > > downloadBlob(
	std::shared_ptr< network::NetworkContext > network,
	Network::Request request,
	std::string user_agent )
{
	auto body { co_await openResponseBody( std::move( network ), std::move( request ), std::move( user_agent ) ) };
	co_return co_await body->takeBlob( std::string {} );
}

folly::coro::Task<> importUrl(
	std::shared_ptr< network::NetworkContext > network,
	std::shared_ptr< ParserHost > host,
	UrlImport job,
	folly::CancellationToken cancellation )
{
	if ( cancellation.isCancellationRequested() ) throw folly::OperationCancelled {};

	auto source_url { job.request.url };
	if ( co_await host->reuseUrlImport( source_url, job.metadata ) ) co_return;

	auto blob { co_await folly::coro::co_withCancellation(
		std::move( cancellation ),
		downloadBlob( std::move( network ), std::move( job.request ), host->userAgent() ) ) };
	const auto outcome { co_await host->importFile(
		ParserImport {
			std::move( blob ), std::move( job.filename ), std::move( job.metadata ), std::move( source_url ) } ) };
	if ( !outcome.metadata_error.empty() ) throw std::runtime_error { outcome.metadata_error };
}

static std::string importFilename( const ada::url_aggregator& url )
{
	const auto path { url.get_pathname() };
	const auto name { path.substr( path.rfind( '/' ) + 1 ) };
	if ( name.empty() ) return std::string { url.get_hostname() };

	return std::string { name };
}

folly::coro::Task<> importDirectUrl(
	std::shared_ptr< network::NetworkContext > network,
	std::shared_ptr< ParserHost > host,
	ada::url_aggregator url )
{
	const std::string href { url.get_href() };
	Json::Value metadata { Json::objectValue };
	metadata[ "filename" ] = importFilename( url );
	Json::Value source { Json::objectValue };
	source[ "url" ] = href;
	source[ "type" ] = "file";
	metadata[ "urls" ].append( source );
	metadata[ "discoveredUrls" ] = Json::Value { Json::arrayValue };
	metadata[ "tags" ] = Json::Value { Json::objectValue };
	metadata[ "metadata" ] = Json::Value { Json::objectValue };
	auto filename { metadata[ "filename" ].asString() };
	const auto& cancellation { co_await folly::coro::co_current_cancellation_token };
	co_await importUrl(
		std::move( network ),
		std::move( host ),
		{ { .url = href }, std::move( filename ), std::move( metadata ) },
		cancellation );
}

} // namespace idhan::downloader
