#include "importHistory.hpp"

#include <utility>

#include "MimeIDs.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/db/DBTransaction.hpp"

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
					    WHERE cluster_store_time IS NOT NULL OR cluster_delete_time IS NOT NULL
					),
					imported AS (
					    SELECT
					        imported_day AS day,
					        COUNT(*) AS imported,
					        SUM(size) AS imported_size
					    FROM shifted
					    WHERE imported_day IS NOT NULL
					    GROUP BY imported_day
					),
					deleted AS (
					    SELECT
					        deleted_day AS day,
					        COUNT(*) AS deleted,
					        SUM(size) AS deleted_size,
					        -- Only subtract files previously counted as imports.
					        COUNT(imported_day) AS stored_deletions,
					        SUM(size) FILTER (WHERE imported_day IS NOT NULL) AS stored_deleted_size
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
					        COALESCE(deleted.deleted_size, 0) AS deleted_size,
					        COALESCE(deleted.stored_deletions, 0) AS stored_deletions,
					        COALESCE(deleted.stored_deleted_size, 0) AS stored_deleted_size
					    FROM imported
					        FULL JOIN deleted USING (day)
					),
					totals AS (
					    SELECT
					        day,
					        imported,
					        imported_size,
					        deleted,
					        deleted_size,
					        SUM(imported - stored_deletions) OVER (ORDER BY day) AS total,
					        SUM(imported_size - stored_deleted_size) OVER (ORDER BY day) AS total_size
					    FROM days
					)
					SELECT
					    to_char(day, 'YYYY-MM-DD'),
					    imported::bigint,
					    imported_size::bigint,
					    deleted::bigint,
					    total::bigint,
					    total_size::bigint,
					    deleted_size::bigint
					FROM totals
					WHERE ($2::date IS NULL OR day >= $2::date)
					    AND ($3::date IS NULL OR day <= $3::date)
					ORDER BY day
				)SQL",
				std::move( bindings ) )
			.rows< std::string, std::int64_t, std::int64_t, std::int64_t, std::int64_t, std::int64_t, std::int64_t >()
	};

	std::vector< ImportHistoryDay > days {};
	days.reserve( rows.size() );

	for ( const auto& [ day, imported, imported_size, deleted, total, total_size, deleted_size ] : rows )
		days.emplace_back( day, imported, imported_size, deleted, total, total_size, deleted_size );

	co_return days;
}

runtime::Task< std::int64_t > backdateImportTimes(
	DBContext& db,
	std::vector< std::vector< std::byte > > hashes,
	std::vector< std::int64_t > import_times,
	std::vector< std::int64_t > sizes )
{
	DBBindings bindings {};
	bindings.bind( std::move( hashes ) );
	bindings.bind( std::move( import_times ) );
	bindings.bind( std::move( sizes ) );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					WITH incoming AS (
					    SELECT
					        records.record_id,
					        TIMESTAMP 'epoch' + MIN(requested.import_time) * INTERVAL '1 second' AS import_time,
					        MAX(requested.size) AS size
					    FROM unnest($1::bytea[], $2::bigint[], $3::bigint[]) AS requested (sha256, import_time, size)
					        JOIN records USING (sha256)
					    GROUP BY records.record_id
					),
					updated AS (
					    UPDATE file_info
					    SET cluster_store_time = LEAST(file_info.cluster_store_time, incoming.import_time),
					        size = CASE WHEN file_info.size = 0 THEN incoming.size ELSE file_info.size END
					    FROM incoming
					    WHERE file_info.record_id = incoming.record_id
					        AND file_info.cluster_store_time IS NOT NULL
					        AND (file_info.cluster_store_time > incoming.import_time
					             OR (file_info.size = 0 AND incoming.size > 0))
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

runtime::Task< std::int64_t > importDeletedFiles( DBContext& db, const std::vector< DeletedFileHistory >& files )
{
	std::vector< std::vector< std::byte > > hashes;
	std::vector< std::optional< std::int64_t > > imports;
	std::vector< std::int64_t > deletions, sizes;
	for ( const auto& file : files )
	{
		hashes.push_back( file.hash );
		imports.push_back( file.import_time );
		deletions.push_back( file.delete_time );
		sizes.push_back( file.size );
	}

	auto transaction { co_await db.transaction() };
	DBBindings records;
	records.bind( hashes );
	co_await transaction
		.query(
			//language=postgresql
			R"SQL(
				INSERT INTO records (sha256)
				SELECT DISTINCT input.sha256 FROM unnest($1::bytea[]) AS input(sha256)
				WHERE NOT EXISTS (SELECT FROM records WHERE records.sha256 = input.sha256)
				ORDER BY input.sha256
				ON CONFLICT (sha256) DO NOTHING
			)SQL",
			std::move( records ) )
		.result();

	// A history import must never remove a stored file or replace an IDHAN deletion.
	DBBindings bindings;
	bindings.bind( hashes );
	bindings.bind( imports );
	bindings.bind( deletions );
	bindings.bind( sizes );
	bindings.bind( static_cast< MimeID >( mime_ids::UNKNOWN ) );
	const auto rows {
		co_await transaction
			.query(
				//language=postgresql
				R"SQL(
					WITH updated AS (
						INSERT INTO file_info (record_id, cluster_store_time, cluster_delete_time, size, mime_id)
						SELECT record_id,
						       TIMESTAMP 'epoch' + MIN(imported) * INTERVAL '1 second',
						       TIMESTAMP 'epoch' + MAX(deleted) * INTERVAL '1 second',
						       MAX(input.size), $5
						FROM unnest($1::bytea[], $2::bigint[], $3::bigint[], $4::bigint[])
						     AS input(sha256, imported, deleted, size)
						JOIN records USING (sha256)
						GROUP BY record_id
						ORDER BY record_id
						ON CONFLICT (record_id) DO UPDATE SET size = excluded.size
						WHERE file_info.cluster_delete_time IS NOT NULL
						  AND file_info.cluster_id IS NULL
						  AND file_info.size = 0 AND excluded.size > 0
						RETURNING record_id
					)
					SELECT count(*) FROM updated
				)SQL",
				std::move( bindings ) )
			.rows< std::int64_t >()
	};
	co_await transaction.commit();
	co_return std::get< 0 >( rows.row( 0 ) );
}

} // namespace idhan::db
