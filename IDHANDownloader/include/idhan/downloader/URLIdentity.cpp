#include "URLIdentity.hpp"

#include <algorithm>
#include <utility>
#include <vector>

namespace idhan::downloader
{

ada::url_aggregator normalizeQuery(
	ada::url_aggregator url,
	const bool sort,
	const std::function< bool( std::string_view ) >& keep )
{
	const auto search { url.get_search() };
	if ( search.empty() ) return url;

	if ( !sort && !keep ) return url;

	std::vector< std::pair< std::string, std::string_view > > fields {};
	for ( std::size_t start { 1 }; start < search.size(); )
	{
		const auto end { std::min( search.find( '&', start ), search.size() ) };
		const auto field { search.substr( start, end - start ) };
		start = end + 1;
		if ( field.empty() ) continue;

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

} // namespace idhan::downloader
