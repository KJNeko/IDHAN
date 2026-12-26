#include "HttpUrl.hpp"

#include <format>
#include <stdexcept>
#include <utility>

namespace idhan::downloader
{

static bool isHttpProtocol( const std::string_view protocol )
{
	return protocol == "http:" || protocol == "https:";
}

std::optional< ada::url_aggregator > tryParseHttpUrl( const std::string_view url )
{
	auto parsed { ada::parse< ada::url_aggregator >( url ) };
	if ( !parsed || !isHttpProtocol( parsed->get_protocol() ) ) return std::nullopt;

	return std::move( *parsed );
}

ada::url_aggregator parseHttpUrl(
	const std::string_view url,
	const ada::url_aggregator* base,
	const std::string_view field )
{
	auto parsed { ada::parse< ada::url_aggregator >( url, base ) };
	if ( !parsed ) throw std::invalid_argument { std::format( "Could not parse {}", field ) };

	const auto protocol { parsed->get_protocol() };
	if ( !isHttpProtocol( protocol ) )
		throw std::invalid_argument { std::format(
			"Expected an HTTP or HTTPS URL for {}, got scheme '{}'",
			field,
			protocol.substr( 0, protocol.size() - 1 ) ) };

	return std::move( *parsed );
}

} // namespace idhan::downloader
