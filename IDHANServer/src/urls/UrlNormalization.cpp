#include "UrlNormalization.hpp"

#include <ada.h>
#include <algorithm>
#include <format>
#include <utility>

#include "idhan/downloader/URLIdentity.hpp"

namespace idhan::helpers
{

static std::string withDefaultScheme( const std::string_view url )
{
	if ( url.starts_with( "//" ) ) return "https:" + std::string { url };

	const auto separator { url.find( "://" ) };
	if ( separator < url.find_first_of( "/?#" ) ) return std::string { url };

	return "https://" + std::string { url };
}

std::expected< std::string, UrlNormalizationError > normalizeUrlSync( const std::string_view url )
{
	auto parsed { ada::parse< ada::url_aggregator >( withDefaultScheme( url ) ) };
	if ( !parsed ) return std::unexpected( UrlNormalizationError { std::format( "Invalid URL: {}", url ) } );

	if ( !parsed->has_opaque_path )
	{
		const auto path { parsed->get_pathname() };
		if ( path.contains( "//" ) )
		{
			std::string collapsed {};
			collapsed.reserve( path.size() );
			for ( const char character : path )
			{
				if ( character == '/' && collapsed.ends_with( '/' ) ) continue;

				collapsed += character;
			}
			parsed->set_pathname( collapsed );
		}
	}

	if ( parsed->get_search().empty() )
	{
		parsed->set_search( "" );
		return std::string { parsed->get_href() };
	}

	const auto normalized { downloader::normalizeQuery( std::move( *parsed ), true ) };
	return std::string { normalized.get_href() };
}

runtime::Task< std::expected< std::vector< std::string >, UrlNormalizationError > > normalizeUrls(
	std::vector< std::string > urls )
{
	for ( auto& url : urls )
	{
		auto normalized_e { normalizeUrlSync( url ) };
		if ( !normalized_e.has_value() ) co_return std::unexpected( std::move( normalized_e.error() ) );

		auto& normalized { normalized_e.value() };
		url = std::move( normalized );
	}
	co_return urls;
}

runtime::Task< std::expected< std::string, UrlNormalizationError > > normalizeUrl( std::string url )
{
	co_return normalizeUrlSync( url );
}

runtime::Task< std::expected< std::vector< std::string >, UrlNormalizationError > > urlSpellings(
	std::vector< std::string > urls )
{
	const auto original_count { urls.size() };
	for ( std::size_t index {}; index < original_count; ++index )
	{
		auto normalized_e { normalizeUrlSync( urls[ index ] ) };
		if ( !normalized_e.has_value() ) continue;

		auto& normalized { normalized_e.value() };
		urls.emplace_back( std::move( normalized ) );
	}

	std::ranges::sort( urls );
	const auto duplicates { std::ranges::unique( urls ) };
	urls.erase( duplicates.begin(), duplicates.end() );
	co_return urls;
}

} // namespace idhan::helpers
