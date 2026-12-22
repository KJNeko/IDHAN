#include "SearchFetch.hpp"

#include "logging/format_ns.hpp"

namespace idhan::httpapi::searchfetch
{
std::string FileScope::predicate( db::DBBindings& bindings ) const
{
	if ( all ) return "TRUE";

	std::string condition = stored ? "file_is_stored(fi)" : "FALSE";
	if ( !stored && !clusters.empty() )
	{
		bindings.bind( clusters );
		condition = format_ns::format(
			"(file_is_stored(fi) AND fi.cluster_id=ANY(${}::smallint[]))", bindings.values().size() );
	}
	if ( deleted ) condition = "(" + condition + " OR fi.cluster_delete_time IS NOT NULL)";
	return condition;
}

std::string_view tagMappingTable( const HydrusDisplayType display )
{
	return display == HydrusDisplayType::STORED ? "active_tag_mappings" : "active_tag_mappings_final";
}

// This is a planning hint only. A concurrent edit cannot change membership
// in the search, which is evaluated in its entirety by one SQL statement.
runtime::Task<> orderByRarity(
	db::DBContext& db,
	const HydrusDisplayType display,
	const std::vector< TagDomainID >& domains,
	std::vector< TagID >& tags )
{
	if ( tags.size() < 2 ) co_return;
	db::DBBindings bindings;
	bindings.bind( tags );
	bindings.bind( domains );
	const auto countColumn = display == HydrusDisplayType::STORED ? "storage_count" : "display_count";
	const auto rows =
		co_await db
			.query(
				format_ns::format(
					R"SQL(
        SELECT t.tag_id FROM unnest($1::bigint[]) t(tag_id)
        LEFT JOIN tag_counts c ON c.tag_id=t.tag_id
          AND (cardinality($2::smallint[])=0 OR c.tag_domain_id=ANY($2))
        GROUP BY t.tag_id ORDER BY coalesce(sum(c.{}),0),t.tag_id
    )SQL",
					countColumn ),
				std::move( bindings ) )
			.rows< TagID >();
	tags.clear();
	for ( const auto& [ id ] : rows ) tags.push_back( id );
}
} // namespace idhan::httpapi::searchfetch
