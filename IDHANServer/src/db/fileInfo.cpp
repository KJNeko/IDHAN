#include "fileInfo.hpp"

#include <span>
#include <utility>

#include "LookupCaches.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/db/DBTransaction.hpp"
#include "notifications/MissingFiles.hpp"

namespace idhan::db
{

runtime::Task< UrlRecordLookup > recordsForUrl( DBContext& db, std::string url )
{
	DBBindings bindings {};
	bindings.bind( std::move( url ) );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
				SELECT u.url_type::text, fi.cluster_store_time IS NOT NULL OR fi.cluster_delete_time IS NOT NULL,
				       CASE WHEN fi.cluster_id IS NOT NULL AND fi.cluster_store_time IS NOT NULL
				                 AND fi.cluster_delete_time IS NULL THEN fi.record_id END
				FROM urls u
				    LEFT JOIN url_mappings m USING (url_id)
				    LEFT JOIN file_info fi ON fi.record_id = m.record_id
				WHERE u.url = $1
				ORDER BY fi.record_id
			)SQL",
				std::move( bindings ) )
			.rows< std::string, bool, std::optional< RecordID > >()
	};
	UrlRecordLookup result {};
	for ( auto [ type, previously_imported, record_id ] : rows )
	{
		if ( !result.type ) result.type = std::move( type );

		result.previously_imported |= previously_imported;
		if ( record_id ) result.stored_record_ids.push_back( *record_id );
	}
	co_return result;
}

runtime::Task< std::vector< UrlFileStatus > > fileStatusesForUrls( DBContext& db, std::vector< std::string > urls )
{
	DBBindings bindings {};
	bindings.bind( std::move( urls ) );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT DISTINCT
					    r.sha256,
					    fi.cluster_delete_time IS NOT NULL AS deleted
					FROM urls u
					    JOIN url_mappings m USING (url_id)
					    JOIN records r USING (record_id)
					    JOIN file_info fi USING (record_id)
					WHERE u.url = ANY ($1::text[])
					    AND (fi.cluster_delete_time IS NOT NULL
					         OR (fi.cluster_id IS NOT NULL AND fi.cluster_store_time IS NOT NULL))
					ORDER BY
					    r.sha256
				)SQL",
				std::move( bindings ) )
			.rows< std::span< const std::byte >, bool >()
	};
	std::vector< UrlFileStatus > statuses {};
	statuses.reserve( rows.size() );
	for ( const auto& [ bytes, deleted ] : rows ) statuses.emplace_back( SHA256::fromBuffer( bytes ), deleted );

	co_return statuses;
}

runtime::Task< std::optional< RecordID > > findMissingRecordForHash( DBContext& db, const SHA256& hash )
{
	DBBindings bindings {};
	bindings.bind( std::vector< std::byte > { hash.data().begin(), hash.data().end() } );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    record_id
					FROM records
					    JOIN missing_files USING (record_id)
					WHERE sha256 = $1
				)SQL",
				std::move( bindings ) )
			.rows< RecordID >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task< bool > isRecordFileMissing( DBContext& db, const RecordID record_id )
{
	DBBindings bindings {};
	bindings.bind( record_id );
	const auto rows {
		co_await db
				 .query(
					 //language=postgresql
					 R"SQL(
					SELECT
					    EXISTS (
					        SELECT
					            1
					        FROM missing_files
					        WHERE record_id = $1
					    )
				)SQL",
					 std::move( bindings ) )
				 .rows< bool >()
	};
	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task< std::optional< RecordFileState > > findRecordFileState( DBContext& db, const SHA256& hash )
{
	DBBindings bindings {};
	bindings.bind( std::vector< std::byte > { hash.data().begin(), hash.data().end() } );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					-- $1: SHA-256. Column order matches RecordFileState decoding in fileInfo.cpp.
					SELECT r.record_id,
					       fi.cluster_id,
					       fi.mime_id,
					       fi.extension,
					       m.best_extension,
					       fi.size,
					       (extract(epoch FROM fi.file_mtime) * 1000000)::bigint,
					       (extract(epoch FROM fi.file_ctime) * 1000000)::bigint,
					       fi.cluster_store_time IS NOT NULL,
					       EXISTS (SELECT 1
					               FROM metadata md
					               WHERE md.record_id = r.record_id)
					FROM records r
					         LEFT JOIN file_info fi USING (record_id)
					         LEFT JOIN mime m USING (mime_id)
					WHERE r.sha256 = $1;
				)SQL",
				std::move( bindings ) )
			.rows<
				RecordID,
				std::optional< ClusterID >,
				std::optional< MimeID >,
				std::optional< std::string >,
				std::optional< std::string >,
				std::optional< std::int64_t >,
				std::optional< std::int64_t >,
				std::optional< std::int64_t >,
				bool,
				bool >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	const auto& [ record_id, cluster_id, mime_id, extension, best, size, mtime, btime, stored, metadata ] {
		rows.row( 0 )
	};
	co_return RecordFileState { record_id, cluster_id, mime_id, extension, best, size, mtime, btime, stored, metadata };
}

// Written once during startup, before requests are accepted.
static std::vector< MimeID > mime_ids_at_startup;

std::span< const MimeID > preloadedMimeIds()
{
	return mime_ids_at_startup;
}

runtime::Task<> preloadMimes( DBContext& db )
{
	auto& mimes { cache::mimes() };
	if ( !mimes.stats().capacity ) co_return;

	const auto rows {
		co_await db.query( "SELECT mime_id, name, best_extension FROM mime" ).rows< MimeID, std::string, std::string >()
	};
	for ( const auto& [ id, name, extension ] : rows )
	{
		mimes.insert( id, { name, extension } );
		mime_ids_at_startup.push_back( id );
	}
}

static runtime::Task< std::optional< cache::Mime > > findMime( DBContext& db, const MimeID mime_id )
{
	auto& mimes { cache::mimes() };
	if ( auto mime { mimes.lookup( mime_id ) } ) co_return mime;

	DBBindings bindings {};
	bindings.bind( mime_id );
	const auto rows {
		co_await db.query( "SELECT name, best_extension FROM mime WHERE mime_id = $1", std::move( bindings ) )
			.rows< std::string, std::string >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	const auto& [ name, extension ] { rows.row( 0 ) };
	mimes.insert( mime_id, { name, extension } );
	co_return cache::Mime { name, extension };
}

runtime::Task< std::optional< std::string > > mimeName( DBContext& db, const MimeID mime_id )
{
	auto mime { co_await findMime( db, mime_id ) };
	if ( !mime ) co_return std::nullopt;
	co_return std::move( mime->name );
}

runtime::Task< std::optional< std::string > > bestMimeExtension( DBContext& db, const MimeID mime_id )
{
	auto mime { co_await findMime( db, mime_id ) };
	if ( !mime ) co_return std::nullopt;
	co_return std::move( mime->best_extension );
}

runtime::Task< void > storeRecordFileInfo(
	DBContext& db,
	const RecordID record_id,
	const ClusterID cluster_id,
	const std::int64_t size,
	const std::optional< MimeID > mime_id,
	std::string extension,
	const filesystem::FileTimes times )
{
	const bool was_missing { co_await isRecordFileMissing( db, record_id ) };
	DBBindings bindings {};
	bindings.bind( record_id );
	bindings.bind( cluster_id );
	bindings.bind( size );
	bindings.bind( mime_id );
	bindings.bind( std::move( extension ) );
	bindings.bind( filesystem::toMicroseconds( times.mtime ) );
	bindings.bind( filesystem::toMicroseconds( times.btime ) );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
				-- $1: RecordID; $2: ClusterID; $3: size; $4: optional MimeID; $5: extension.
				-- $6: modification time in epoch microseconds; $7: optional birth time in epoch microseconds.
				INSERT INTO file_info (record_id, cluster_id, size, mime_id, extension, file_mtime, file_ctime, cluster_store_time)
				VALUES ($1, $2, $3, $4, $5, TIMESTAMP 'epoch' + $6::bigint * INTERVAL '1 microsecond',
				        TIMESTAMP 'epoch' + $7::bigint * INTERVAL '1 microsecond', now())
				ON CONFLICT (record_id)
				    DO UPDATE SET cluster_id         = $2,
				                  size               = $3,
				                  mime_id            = $4,
				                  extension          = $5,
				                  file_mtime         = EXCLUDED.file_mtime,
				                  file_ctime         = EXCLUDED.file_ctime,
				                  cluster_store_time = COALESCE(file_info.cluster_store_time, now());
			)SQL",
			std::move( bindings ) )
		.result();
	if ( was_missing ) notifications::onFileFound( record_id );
}

runtime::Task< void > updateRecordFileTimes(
	DBTransaction& transaction,
	const RecordID record_id,
	const filesystem::FileTimes times )
{
	DBBindings bindings {};
	bindings.bind( filesystem::toMicroseconds( times.mtime ) );
	bindings.bind( filesystem::toMicroseconds( times.btime ) );
	bindings.bind( record_id );
	co_await transaction
		.query(
			//language=postgresql
			R"SQL(
				UPDATE
				    file_info
				SET file_mtime = TIMESTAMP 'epoch' + $1::bigint * INTERVAL '1 microsecond',
				    file_ctime = TIMESTAMP 'epoch' + $2::bigint * INTERVAL '1 microsecond'
				WHERE record_id = $3
			)SQL",
			std::move( bindings ) )
		.result();
}

runtime::Task< std::vector< ClusterRecordFile > > clusterRecordFiles(
	DBContext& db,
	const ClusterID cluster_id,
	const RecordID after_record_id,
	const std::int32_t limit )
{
	DBBindings bindings {};
	bindings.bind( cluster_id );
	bindings.bind( after_record_id );
	bindings.bind( limit );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					-- $1: ClusterID; $2: exclusive RecordID cursor; $3: page size.
					SELECT fi.record_id,
					       r.sha256,
					       COALESCE(fi.extension, m.best_extension, '')
					FROM file_info fi
					         JOIN records r USING (record_id)
					         LEFT JOIN mime m USING (mime_id)
					WHERE fi.cluster_id = $1
					  AND fi.record_id > $2
					ORDER BY fi.record_id
					LIMIT $3;
				)SQL",
				std::move( bindings ) )
			.rows< RecordID, std::span< const std::byte >, std::string >()
	};
	std::vector< ClusterRecordFile > files {};
	files.reserve( rows.size() );
	for ( const auto& [ record_id, hash_bytes, extension ] : rows )
		files.push_back( ClusterRecordFile { record_id, SHA256::fromBuffer( hash_bytes ), extension } );
	co_return files;
}

runtime::Task< void > detachMissingRecordFile( DBContext& db, const RecordID record_id, const ClusterID cluster_id )
{
	DBBindings bindings {};
	bindings.bind( record_id );
	bindings.bind( cluster_id );
	const auto changed {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					UPDATE
					    file_info
					SET cluster_id = NULL
					WHERE record_id = $1
					    AND cluster_id = $2
					    AND cluster_delete_time IS NULL
					RETURNING record_id
				)SQL",
				std::move( bindings ) )
			.rows< RecordID >()
	};
	if ( !changed.empty() ) notifications::onFileMissing( record_id );
}

} // namespace idhan::db
