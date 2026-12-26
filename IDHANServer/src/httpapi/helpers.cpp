#include "helpers.hpp"

#include <algorithm>
#include <format>

#include "caching/recordCaches.hpp"

namespace idhan::httpapi
{

runtime::Task< std::expected< void, http::Response > > validateRecordIds(
	std::vector< RecordID > record_ids,
	db::DBContext& db )
{
	for ( const auto record_id : record_ids )
		if ( record_id <= 0 )
			co_return std::unexpected( http::Response::error( 400, "Record IDs must be positive integers" ) );

	auto& cache { caching::recordExistsCache() };
	cache.removeKnown( record_ids );
	if ( record_ids.empty() ) co_return {};

	deduplicateIds( record_ids );

	db::DBBindings bindings {};
	bindings.bind( record_ids );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    record_id
					FROM records
					WHERE record_id = ANY ($1)
				)SQL",
				std::move( bindings ) )
			.rows< RecordID >()
	};

	if ( rows.size() == record_ids.size() )
	{
		cache.insertAll( record_ids );
		co_return {};
	}

	std::vector< RecordID > found_ids {};
	found_ids.reserve( rows.size() );
	for ( const auto& [ record_id ] : rows ) found_ids.push_back( record_id );
	cache.insertAll( found_ids );
	std::ranges::sort( found_ids );

	for ( const auto record_id : record_ids )
		if ( !std::ranges::binary_search( found_ids, record_id ) )
			co_return std::unexpected(
				http::Response::error( 404, std::format( "Record {} does not exist", record_id ) ) );

	co_return {};
}

} // namespace idhan::httpapi
