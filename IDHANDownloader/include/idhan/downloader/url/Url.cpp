#include "Url.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "../SensitiveQuery.hpp"

namespace idhan::downloader
{

static thread_local bool suppress_url_change_logs {};

ScopedUrlChangeLogSuppression::ScopedUrlChangeLogSuppression() noexcept :
  m_previous( std::exchange( suppress_url_change_logs, true ) )
{}

ScopedUrlChangeLogSuppression::~ScopedUrlChangeLogSuppression()
{
	suppress_url_change_logs = m_previous;
}

static bool logsUrlChanges()
{
	return !suppress_url_change_logs && spdlog::should_log( spdlog::level::trace );
}

std::optional< ada::url_aggregator > parseUrl( const std::string_view url )
{
	auto parsed { ada::parse< ada::url_aggregator >( url ) };
	if ( !parsed ) return std::nullopt;

	return std::move( *parsed );
}

static ada::url_aggregator transformQuery(
	ada::url_aggregator url,
	const bool sort,
	const std::function< bool( std::string_view ) >& keep )
{
	const auto search { url.get_search() };
	if ( search.empty() ) return url;

	if ( !sort && !keep ) return url;

	std::vector< std::pair< std::string, std::string_view > > fields {};
	for ( std::size_t start { 1 }; start <= search.size(); )
	{
		const auto end { std::min( search.find( '&', start ), search.size() ) };
		const auto field { search.substr( start, end - start ) };
		start = end + 1;
		ada::url_search_params decoded { "name=" + std::string { field.substr( 0, field.find( '=' ) ) } };
		const auto name { decoded.get( "name" ).value_or( std::string_view {} ) };
		if ( keep && !keep( name ) ) continue;

		fields.emplace_back( name, field );
	}

	if ( sort ) std::ranges::stable_sort( fields, {}, &std::pair< std::string, std::string_view >::first );

	std::string query;
	for ( const auto& val : fields | std::views::values )
	{
		query += query.empty() ? '?' : '&';
		query += val;
	}

	url.set_search( query );
	return url;
}

static void logUrlChange(
	const std::string_view operation,
	const std::optional< ada::url_aggregator >& original,
	const ada::url_aggregator& result )
{
	if ( !original || original->get_href() == result.get_href() ) return;

	const auto before { logSafeUrl( *original, true ) };
	const auto after { logSafeUrl( result, true ) };
	if ( before != after ) spdlog::trace( "URL {} {} -> {}", operation, before, after );
}

ada::url_aggregator normalizeQuery( ada::url_aggregator url, const bool sort )
{
	const auto original { logsUrlChanges() ? std::optional { url } : std::nullopt };
	auto normalized { transformQuery( std::move( url ), sort, {} ) };
	logUrlChange( "normalization", original, normalized );

	return normalized;
}

ada::url_aggregator filterQueryParameters(
	ada::url_aggregator url,
	const std::function< bool( std::string_view ) >& keep )
{
	return transformQuery( std::move( url ), false, keep );
}

ada::url_aggregator canonicalizeUrl(
	ada::url_aggregator url,
	const bool sort,
	const std::function< bool( std::string_view ) >& keep,
	const bool keep_fragment )
{
	const auto original { logsUrlChanges() ? std::optional { url } : std::nullopt };
	auto canonical { transformQuery( std::move( url ), sort, keep ) };
	if ( !keep_fragment ) canonical.set_hash( "" );

	logUrlChange( "canonicalization", original, canonical );
	return canonical;
}

} // namespace idhan::downloader
