#include "UrlNormalization.hpp"

#include <ada.h>
#include <algorithm>
#include <atomic>
#include <utility>

#include "idhan/downloader/ParserRegistry.hpp"
#include "idhan/downloader/url/Url.hpp"

namespace idhan::helpers
{

static std::atomic< std::shared_ptr< ParserRegistry > > url_registry;

void setUrlClassRegistry( std::shared_ptr< ParserRegistry > registry )
{
	url_registry.store( std::move( registry ) );
}

std::shared_ptr< ParserRegistry > urlClassRegistry()
{
	return url_registry.load();
}

static std::string withDefaultScheme( const std::string_view url )
{
	if ( url.starts_with( "//" ) ) return "https:" + std::string { url };

	const auto separator { url.find( "://" ) };
	if ( separator < url.find_first_of( "/?#" ) ) return std::string { url };

	return "https://" + std::string { url };
}

static std::optional< std::string > legacyNormalizedUrl( const std::string_view url )
{
	auto parsed { ada::parse< ada::url_aggregator >( withDefaultScheme( url ) ) };
	if ( !parsed ) return std::nullopt;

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

static std::optional< ada::url_aggregator > parseStoredUrl( const std::string_view url )
{
	auto parsed { downloader::parseUrl( url ) };
	if ( !parsed ) parsed = downloader::parseUrl( withDefaultScheme( url ) );

	return parsed;
}

std::expected< CanonicalUrl, UrlNormalizationError > identifyUrl(
	const std::string_view url,
	const std::shared_ptr< ParserRegistry >& registry )
{
	auto parsed { parseStoredUrl( url ) };
	if ( !parsed ) return std::unexpected( UrlNormalizationError { "Invalid URL" } );

	if ( !registry )
		return CanonicalUrl { .url = std::string { downloader::normalizeQuery( std::move( *parsed ) ).get_href() } };

	auto identity { registry->identify( *parsed ) };
	return CanonicalUrl { .url = std::move( identity.canonical_url ), .type = identity.type };
}

std::expected< std::string, UrlNormalizationError > canonicalizeUrl(
	const std::string_view url,
	const std::shared_ptr< ParserRegistry >& registry )
{
	auto identified { identifyUrl( url, registry ) };
	if ( !identified ) return std::unexpected( std::move( identified.error() ) );

	return std::move( identified->url );
}

std::expected< std::string, UrlNormalizationError > canonicalizeUrl( const std::string_view url )
{
	const auto registry { urlClassRegistry() };
	return canonicalizeUrl( url, registry );
}

runtime::Task< std::expected< std::vector< CanonicalUrl >, UrlNormalizationError > > identifyUrls(
	std::vector< std::string > urls,
	const bool normalize )
{
	const auto registry { urlClassRegistry() };
	std::vector< CanonicalUrl > identified {};
	identified.reserve( urls.size() );
	for ( const auto& url : urls )
	{
		auto canonical { identifyUrl( url, registry ) };
		if ( !canonical ) co_return std::unexpected( std::move( canonical.error() ) );

		if ( !normalize ) canonical->url = url;
		identified.push_back( std::move( *canonical ) );
	}

	co_return identified;
}

static void appendUrlSpellings(
	std::vector< std::string >& spellings,
	const std::string_view url,
	const std::shared_ptr< ParserRegistry >& registry )
{
	if ( auto canonical { canonicalizeUrl( url, registry ) }; canonical && *canonical != url )
		spellings.push_back( std::move( *canonical ) );

	auto legacy { legacyNormalizedUrl( url ) };
	if ( legacy && !std::ranges::contains( spellings, *legacy ) ) spellings.push_back( std::move( *legacy ) );
}

std::vector< std::string > urlSpellings( const std::string_view url )
{
	const auto registry { urlClassRegistry() };
	std::vector< std::string > spellings { std::string { url } };
	appendUrlSpellings( spellings, url, registry );
	return spellings;
}

runtime::Task< std::expected< std::vector< std::string >, UrlNormalizationError > > urlSpellings(
	std::vector< std::string > urls )
{
	const auto original_count { urls.size() };
	const auto registry { urlClassRegistry() };
	for ( std::size_t index {}; index < original_count; ++index )
	{
		const auto original { urls[ index ] };
		appendUrlSpellings( urls, original, registry );
	}

	std::ranges::sort( urls );
	const auto duplicates { std::ranges::unique( urls ) };
	urls.erase( duplicates.begin(), duplicates.end() );
	co_return urls;
}

} // namespace idhan::helpers
