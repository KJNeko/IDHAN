#include "UrlNormalization.hpp"

#include <ada.h>
#include <algorithm>
#include <format>
#include <utility>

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

	const std::string_view search { parsed->get_search() };
	std::string query {};
	if ( !search.empty() )
	{
		std::vector< std::pair< std::string, std::string_view > > fields {};
		std::size_t start { 1 };
		while ( start < search.size() )
		{
			const auto end { std::min( search.find( '&', start ), search.size() ) };
			const auto field { search.substr( start, end - start ) };
			start = end + 1;
			if ( field.empty() ) continue;

			ada::url_search_params parameter { "name=" + std::string { field.substr( 0, field.find( '=' ) ) } };
			fields.emplace_back( std::string { parameter.get( "name" ).value_or( std::string_view {} ) }, field );
		}

		std::ranges::stable_sort( fields, {}, &std::pair< std::string, std::string_view >::first );
		for ( const auto& [ name, field ] : fields )
		{
			query += query.empty() ? '?' : '&';
			query += field;
		}
	}

	parsed->set_search( query );
	return std::string { parsed->get_href() };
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
