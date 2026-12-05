#include "SessionRequests.hpp"

#include <folly/OperationCancelled.h>
#include <folly/coro/CurrentExecutor.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <optional>
#include <stdexcept>
#include <utility>

#include "ParserHost.hpp"
#include "idhan/downloader/HttpUrl.hpp"
#include "idhan/downloader/bindings/fetch/BufferedResponse.hpp"
#include "idhan/downloader/bindings/fetch/HttpSyntax.hpp"
#include "idhan/downloader/bindings/file/Blob.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::downloader
{

using Network = network::NetworkContext;

static constexpr std::array< long, 5 > redirect_statuses { { 301, 302, 303, 307, 308 } };
static constexpr unsigned max_redirects { 10 };

void addHeader( Network::Request& request, std::string name, std::string value )
{
	if ( !network::isHeaderToken( name ) ) throw std::invalid_argument { "Invalid HTTP header name" };

	const bool invalid_value { std::ranges::any_of(
		value,
		[]( const unsigned char character ) { return ( character < 32 && character != '\t' ) || character == 127; } ) };
	if ( invalid_value ) throw std::invalid_argument { "Invalid HTTP header value" };

	request.headers.emplace_back( std::move( name ), std::move( value ) );
}

void addDefaultHeader( Network::Request& request, std::string name, std::string value )
{
	if ( request.hasHeader( name ) ) return;

	addHeader( request, std::move( name ), std::move( value ) );
}

static std::string requestTarget( const std::string_view url )
{
	const auto parsed { tryParseHttpUrl( url ) };
	if ( !parsed ) return "invalid HTTP URL";

	return parsed->get_origin() + std::string { parsed->get_pathname() };
}

static folly::coro::Task< Network::Response > sendFollowingRedirects(
	std::shared_ptr< Network > network,
	Network::Request request,
	std::string user_agent )
{
	addDefaultHeader( request, "User-Agent", user_agent );

	for ( unsigned redirects {};; ++redirects )
	{
		auto response_e { co_await network->request( request ) };
		if ( !response_e.has_value() )
			throw std::runtime_error {
				std::format( "{} {} failed: {}", request.method, requestTarget( request.url ), response_e.error() )
			};

		auto& response { response_e.value() };
		if ( !std::ranges::contains( redirect_statuses, response.status ) ) co_return std::move( response );

		const auto location { std::ranges::find_if(
			response.headers,
			[]( const auto& header ) { return network::equalsIgnoreCase( header.first, "Location" ); } ) };
		if ( location == response.headers.end() ) co_return std::move( response );

		response.body->cancel();
		if ( redirects == max_redirects )
			throw std::runtime_error { "Too many HTTP redirects at " + requestTarget( response.url ) };

		const auto current { parseHttpUrl( response.url ) };
		const auto target { parseHttpUrl( location->second, &current, "HTTP redirect target" ) };
		if ( current.get_origin() != target.get_origin() )
		{
			request.headers.clear();
			addHeader( request, "User-Agent", user_agent );
		}

		request.url = target.get_href();
	}
}

static folly::coro::Task< Network::Response > receive(
	std::shared_ptr< Network > network,
	Network::Request request,
	std::string user_agent,
	const bool allow_errors )
{
	const auto method { request.method };
	auto response {
		co_await sendFollowingRedirects( std::move( network ), std::move( request ), std::move( user_agent ) )
	};

	const bool successful { response.status >= 200 && response.status < 300 };
	if ( successful || allow_errors ) co_return response;

	response.body->cancel();
	throw std::runtime_error {
		std::format( "{} {} returned HTTP {}", method, requestTarget( response.url ), response.status )
	};
}

folly::coro::Task< TextResponse > requestText(
	std::shared_ptr< network::NetworkContext > network,
	Network::Request request,
	std::string user_agent,
	const bool allow_errors )
{
	auto response {
		co_await receive( std::move( network ), std::move( request ), std::move( user_agent ), allow_errors )
	};
	auto text { co_await js::fetch::readResponseText( response.body ) };
	co_return TextResponse { std::move( response ), std::move( text ) };
}

folly::coro::Task< std::shared_ptr< js::Blob > > downloadBlob(
	std::shared_ptr< network::NetworkContext > network,
	Network::Request request,
	std::string user_agent )
{
	const auto response {
		co_await receive( std::move( network ), std::move( request ), std::move( user_agent ), false )
	};
	co_return co_await response.body->takeBlob( std::string {} );
}

std::optional< std::chrono::system_clock::time_point > sensibleFileTime(
	const std::optional< std::chrono::system_clock::time_point > time,
	const std::chrono::system_clock::time_point now )
{
	static constexpr std::chrono::days earliest_sensible { 7 };
	static constexpr std::chrono::seconds newest_margin { 30 };

	if ( !time ) return std::nullopt;

	const std::chrono::sys_seconds epoch {};
	if ( *time <= epoch + earliest_sensible ) return std::nullopt;

	return std::min( *time, now - newest_margin );
}

static std::optional< std::chrono::system_clock::time_point > postTime( const Json::Value& description )
{
	if ( !description.isObject() ) return std::nullopt;

	const auto& posted { description[ "postedAt" ] };
	if ( !posted.isIntegral() ) return std::nullopt;

	const std::chrono::sys_seconds posted_at { std::chrono::seconds { posted.asInt64() } };
	return sensibleFileTime( posted_at, std::chrono::system_clock::now() );
}

folly::coro::Task< ImportOutcome > importChecked( std::shared_ptr< ParserHost > host, ParserImport file )
{
	const auto posted { postTime( file.metadata ) };
	file.source_time = file.remote_mtime;
	const bool post_is_older { posted && ( !file.source_time || *posted < *file.source_time ) };
	if ( post_is_older ) file.source_time = posted;

	auto outcome { co_await host->importFile( std::move( file ) ) };
	if ( !outcome.metadata_error.empty() ) throw std::runtime_error { outcome.metadata_error };

	co_return outcome;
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

	const auto response { co_await folly::coro::co_withCancellation(
		cancellation, receive( std::move( network ), std::move( job.request ), host->userAgent(), false ) ) };
	auto blob { co_await folly::coro::co_withCancellation(
		std::move( cancellation ), response.body->takeBlob( std::string {} ) ) };

	co_await importChecked(
		std::move( host ),
		ParserImport {
			.blob = std::move( blob ),
			.filename = std::move( job.filename ),
			.metadata = std::move( job.metadata ),
			.source_url = std::move( source_url ),
			.remote_mtime = sensibleFileTime( response.body->remoteTime(), std::chrono::system_clock::now() ) } );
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
