#include "Url.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <utility>
#include <vector>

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

std::vector< QueryField > queryFields( const std::string_view search )
{
	std::vector< QueryField > fields {};
	for ( std::size_t start { 1 }; start <= search.size(); )
	{
		const auto end { std::min( search.find( '&', start ), search.size() ) };
		const auto field { search.substr( start, end - start ) };
		start = end + 1;

		const auto raw_name { field.substr( 0, field.find( '=' ) ) };
		std::string name { raw_name };
		const bool encoded { raw_name.find_first_of( "%+" ) != std::string_view::npos };
		if ( encoded )
		{
			ada::url_search_params decoded { "name=" + name };
			name = decoded.get( "name" ).value_or( std::string_view {} );
		}

		fields.push_back( { std::move( name ), raw_name, field } );
	}

	return fields;
}

static ada::url_aggregator transformQuery(
	ada::url_aggregator url,
	const bool sort,
	const std::function< bool( std::string_view ) >& keep )
{
	const auto search { url.get_search() };
	if ( search.empty() ) return url;

	if ( !sort && !keep ) return url;

	auto fields { queryFields( search ) };
	if ( keep ) std::erase_if( fields, [ & ]( const QueryField& field ) { return !keep( field.name ); } );
	if ( sort ) std::ranges::stable_sort( fields, {}, &QueryField::name );

	std::string query;
	for ( const auto& field : fields )
	{
		query += query.empty() ? '?' : '&';
		query += field.field;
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

	spdlog::trace( "URL {} {} -> {}", operation, original->get_href(), result.get_href() );
}

ada::url_aggregator normalizeQuery( ada::url_aggregator url, const bool sort )
{
	const auto original { logsUrlChanges() ? std::optional { url } : std::nullopt };
	auto normalized { transformQuery( std::move( url ), sort, {} ) };
	logUrlChange( "normalization", original, normalized );

	return normalized;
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
