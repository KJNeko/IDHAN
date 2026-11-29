#include "SessionRequests.hpp"

#include <folly/Range.h>
#include <folly/ScopeGuard.h>

#include <ada.h>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

#include "idhan/downloader/bindings/fetch/ReadableStream.hpp"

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

bool hasHeader( const Network::Request& request, const std::string_view name )
{
	return std::ranges::any_of(
		request.headers,
		[ name ]( const auto& header )
		{ return std::ranges::equal( header.first, name, folly::AsciiCaseInsensitive {} ); } );
}

folly::coro::Task< Network::Response > sendFollowingRedirects( Network::Request request, std::string user_agent )
{
	auto network { network::ctx() };
	if ( !hasHeader( request, "User-Agent" ) ) addHeader( request, "User-Agent", user_agent );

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
	Network::Request request,
	std::string user_agent,
	const bool allow_errors )
{
	auto response { co_await sendFollowingRedirects( std::move( request ), std::move( user_agent ) ) };
	auto cancel { folly::makeGuard( [ &response ] { response.body->cancel(); } ) };
	if ( !allow_errors ) checkStatus( response.status );

	std::string text {};
	for ( auto chunk = co_await response.body->read(); !chunk.empty(); chunk = co_await response.body->read() )
		text.append( reinterpret_cast< const char* >( chunk.data() ), chunk.size() );

	cancel.dismiss();
	co_return TextResponse { std::move( response ), std::move( text ) };
}

folly::coro::Task< std::shared_ptr< js::fetch::ReadableStream > > openStream(
	Network::Request request,
	std::string user_agent )
{
	auto response { co_await sendFollowingRedirects( std::move( request ), std::move( user_agent ) ) };
	auto cancel { folly::makeGuard( [ &response ] { response.body->cancel(); } ) };
	checkStatus( response.status );

	auto stream { std::make_shared< js::fetch::ReadableStream >( response.body ) };
	cancel.dismiss();
	co_return stream;
}

} // namespace idhan::downloader
