#include "importHistory.hpp"

#include <utility>

#include "idhan/db/DBContext.hpp"

namespace idhan::db
{

runtime::Task< std::vector< ImportHistoryDay > > importHistory(
	DBContext& db,
	const std::int32_t utc_offset_minutes,
	std::optional< std::string > from,
	std::optional< std::string > to )
{
	DBBindings bindings {};
	bindings.bind( utc_offset_minutes );
	bindings.bind( std::move( from ) );
	bindings.bind( std::move( to ) );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					WITH shifted AS (
					    SELECT
					        (cluster_store_time + make_interval(mins => $1::integer))::date AS imported_day,
					        (cluster_delete_time + make_interval(mins => $1::integer))::date AS deleted_day,
					        size
					    FROM file_info
					    WHERE cluster_store_time IS NOT NULL
					),
					imported AS (
					    SELECT
					        imported_day AS day,
					        COUNT(*) AS imported,
					        SUM(size) AS imported_size
					    FROM shifted
					    GROUP BY imported_day
					),
					deleted AS (
					    SELECT
					        deleted_day AS day,
					        COUNT(*) AS deleted,
					        SUM(size) AS deleted_size
					    FROM shifted
					    WHERE deleted_day IS NOT NULL
					    GROUP BY deleted_day
					),
					days AS (
					    SELECT
					        day,
					        COALESCE(imported.imported, 0) AS imported,
					        COALESCE(imported.imported_size, 0) AS imported_size,
					        COALESCE(deleted.deleted, 0) AS deleted,
					        COALESCE(deleted.deleted_size, 0) AS deleted_size
					    FROM imported
					        FULL JOIN deleted USING (day)
					),
					totals AS (
					    SELECT
					        day,
					        imported,
					        imported_size,
					        deleted,
					        SUM(imported - deleted) OVER (ORDER BY day) AS total,
					        SUM(imported_size - deleted_size) OVER (ORDER BY day) AS total_size
					    FROM days
					)
					SELECT
					    to_char(day, 'YYYY-MM-DD'),
					    imported::bigint,
					    imported_size::bigint,
					    deleted::bigint,
					    total::bigint,
					    total_size::bigint
					FROM totals
					WHERE ($2::date IS NULL OR day >= $2::date)
					    AND ($3::date IS NULL OR day <= $3::date)
					ORDER BY day
				)SQL",
				std::move( bindings ) )
			.rows< std::string, std::int64_t, std::int64_t, std::int64_t, std::int64_t, std::int64_t >()
	};

	std::vector< ImportHistoryDay > days {};
	days.reserve( rows.size() );

	for ( const auto& [ day, imported, imported_size, deleted, total, total_size ] : rows )
		days.emplace_back( day, imported, imported_size, deleted, total, total_size );

	co_return days;
}

runtime::Task< std::int64_t > backdateImportTimes(
	DBContext& db,
	std::vector< std::vector< std::byte > > hashes,
	std::vector< std::int64_t > import_times )
{
	DBBindings bindings {};
	bindings.bind( std::move( hashes ) );
	bindings.bind( std::move( import_times ) );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					WITH incoming AS (
					    SELECT
					        records.record_id,
					        TIMESTAMP 'epoch' + MIN(requested.import_time) * INTERVAL '1 second' AS import_time
					    FROM unnest($1::bytea[], $2::bigint[]) AS requested (sha256, import_time)
					        JOIN records USING (sha256)
					    GROUP BY records.record_id
					),
					updated AS (
					    UPDATE file_info
					    SET cluster_store_time = incoming.import_time
					    FROM incoming
					    WHERE file_info.record_id = incoming.record_id
					        AND file_info.cluster_store_time > incoming.import_time
					    RETURNING 1
					)
					SELECT
					    COUNT(*)::bigint
					FROM updated
				)SQL",
				std::move( bindings ) )
			.rows< std::int64_t >()
	};

	co_return std::get< 0 >( rows.row( 0 ) );
}

} // namespace idhan::db
