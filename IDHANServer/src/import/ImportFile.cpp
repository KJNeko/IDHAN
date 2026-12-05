#include "ImportFile.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "MimeIDs.hpp"
#include "db/fileInfo.hpp"
#include "filesystem/PathHelpers.hpp"
#include "filesystem/VerifiedRecordPath.hpp"
#include "filesystem/clusters/ClusterManager.hpp"
#include "filesystem/clusters/clusterIdentity.hpp"
#include "filesystem/hashFile.hpp"
#include "idhan/io/IOUring.hpp"
#include "filesystem/recordFilePath.hpp"
#include "httpapi/fileMetadata.hpp"
#include "httpapi/records.hpp"
#include "idhan/SHA256.hpp"
#include "idhan/db/DBContext.hpp"
#include "logging/log.hpp"
#include "mime/identifyMime.hpp"
#include "notifications/MissingFiles.hpp"

namespace idhan::imports
{

[[nodiscard]] static runtime::Task< std::expected< bool, ImportError > > storedFileIsValid(
	db::DBContext& db,
	const RecordID record_id,
	const SHA256& expected_sha256 )
{
	auto resolved { co_await filesystem::findPresentRecordFilePath( db, record_id ) };
	if ( !resolved ) co_return std::unexpected( ImportError { 503, resolved.error() } );

	if ( !*resolved ) co_return false;

	auto& path { **resolved };

	try
	{
		const auto actual { co_await filesystem::hashFile( path.path() ) };
		const auto valid { path.verifySync() };
		if ( !valid ) co_return std::unexpected( ImportError { 503, valid.error() } );

		co_return actual == expected_sha256;
	}
	catch ( const std::exception& )
	{
		co_return false;
	}
}

struct ImportTarget
{
	ClusterID id;
	filesystem::ClusterAccess access;
};

[[nodiscard]] static runtime::Task< std::expected< ImportTarget, ImportError > > findBestFolderForImport(
	db::DBContext& db,
	const RecordID record_id )
{
	static constexpr char query[] {
#embed "sql/current_import_cluster.sql" suffix(, )
		'\0'
	};

	db::DBBindings current_bindings {};
	current_bindings.bind( record_id );
	const auto current {
		co_await db.query( query, std::move( current_bindings ) ).rows< std::optional< ClusterID >, bool >()
	};

	if ( !current.empty() )
	{
		const auto& [ cluster_id, delete_time_null ] { current.row( 0 ) };
		const auto info { cluster_id ? filesystem::ClusterManager::getInstance().find( *cluster_id ) : std::nullopt };
		if ( info && delete_time_null && !info->read_only )
		{
			auto cluster { co_await filesystem::openCluster( db, *cluster_id ) };
			if ( !cluster ) co_return std::unexpected( ImportError { 503, cluster.error() } );
			co_return ImportTarget { *cluster_id, std::move( *cluster ) };
		}
	}

	const auto clusters { filesystem::ClusterManager::getInstance().list() };
	if ( clusters.empty() )
		co_return std::unexpected(
			ImportError { 400, "No clusters available, You must create one before importing files" } );
	if ( std::ranges::none_of( clusters, []( const filesystem::ClusterInfo& info ) { return !info.read_only; } ) )
		co_return std::unexpected(
			ImportError { 400, "All clusters are read-only, You must mark one as writable before importing files" } );
	const auto usage {
		co_await db
				 .query(
					 //language=postgresql
					 R"SQL(
					SELECT
					    cluster_id,
					    size_used
					FROM file_clusters
				)SQL" )
				 .rows< ClusterID, std::int64_t >()
	};

	struct ClusterCandidate
	{
		ClusterID id {};
		double score {};
	};

	std::vector< ClusterCandidate > candidates {};
	candidates.reserve( clusters.size() );

	for ( const auto& info : clusters )
	{
		if ( info.read_only ) continue;
		std::int64_t size_used {};
		for ( const auto& [ id, used ] : usage )
			if ( id == info.id )
			{
				size_used = used;
				break;
			}
		const double score {
			info.size_limit <= 0 ? 0.0 : static_cast< double >( size_used ) / static_cast< double >( info.size_limit )
		};
		candidates.push_back( ClusterCandidate { info.id, score } );
	}

	std::ranges::sort( candidates, {}, &ClusterCandidate::score );
	for ( const auto& candidate : candidates )
	{
		auto access { co_await filesystem::openCluster( db, candidate.id ) };
		if ( !access ) continue;

		co_return ImportTarget { candidate.id, std::move( *access ) };
	}

	co_return std::unexpected( ImportError { 503, "No writable cluster has a verified identity" } );
}

[[nodiscard]] static runtime::Task< std::expected< std::string, ImportError > > recordBestExtension(
	db::DBContext& db,
	const RecordID record_id )
{
	db::DBBindings bindings {};
	bindings.bind( record_id );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    best_extension
					FROM mime
					    JOIN file_info USING (mime_id)
					WHERE file_info.record_id = $1
				)SQL",
				std::move( bindings ) )
			.rows< std::optional< std::string > >()
	};

	if ( rows.empty() )
		co_return std::unexpected( ImportError { 500, std::format( "No file info for record {}", record_id ) } );

	co_return std::get< 0 >( rows.row( 0 ) ).value_or( std::string {} );
}

[[nodiscard]] static std::array< timespec, 2 > mtimeOnly( const std::chrono::system_clock::time_point mtime )
{
	const auto since_epoch { mtime.time_since_epoch() };
	const auto seconds { std::chrono::floor< std::chrono::seconds >( since_epoch ) };
	const auto nanoseconds { std::chrono::duration_cast< std::chrono::nanoseconds >( since_epoch - seconds ) };

	return { {
		{ .tv_sec = 0, .tv_nsec = UTIME_OMIT },
		{ .tv_sec = seconds.count(), .tv_nsec = nanoseconds.count() },
	} };
}

[[nodiscard]] static runtime::Task< std::expected< filesystem::FileTimes, ImportError > > writeFileToCluster(
	const std::filesystem::path cluster_path,
	const bool read_only,
	const SHA256 sha256,
	const std::span< const std::byte > data,
	const std::string extension,
	const std::optional< std::chrono::system_clock::time_point > source_time )
{
	if ( read_only ) co_return std::unexpected( ImportError { 500, "Refusing to write into a read-only cluster" } );

	const auto path {
		std::filesystem::absolute( cluster_path ) / filesystem::getClusterRelativePath( sha256, extension )
	};

	int created { co_await IOUring::getInstance().createDirectories( path.parent_path() ) };

	if ( created < 0 )
		co_return std::unexpected(
			ImportError { 500, std::format( "Failed to create cluster directory: {}", std::strerror( -created ) ) } );

	auto mtime { source_time };
	const auto replaced { filesystem::getFileTimes( path ) };
	const bool replaced_is_older { replaced && ( !mtime || replaced->mtime < *mtime ) };
	if ( replaced_is_older ) mtime = replaced->mtime;

	int descriptor { co_await IOUring::getInstance().openFile( path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666 ) };

	if ( descriptor < 0 )
		co_return std::unexpected(
			ImportError {
				500,
				std::format(
					"Failed to open file {} for writing: {}", path.string(), std::strerror( -descriptor ) ) } );

	FileIOUring file { descriptor, 0, FileIOUring::ReadWrite };
	try
	{
		co_await file.write( data );
	}
	catch ( const std::exception& error )
	{
		co_return std::unexpected(
			ImportError { 500, std::format( "Failed to write file {}: {}", path.string(), error.what() ) } );
	}

	if ( mtime )
	{
		const auto file_times { mtimeOnly( *mtime ) };
		if ( ::futimens( descriptor, file_times.data() ) != 0 )
			log::warn( "Could not set the modified time of {}: {}", path.string(), std::strerror( errno ) );
	}

	int closed { co_await file.close() };

	if ( closed < 0 )
		co_return std::unexpected(
			ImportError {
				500, std::format( "Failed to close file {}: {}", path.string(), std::strerror( -closed ) ) } );

	const auto times { filesystem::getFileTimes( path ) };
	if ( !times ) co_return std::unexpected( ImportError { 500, std::format( "Cannot stat {}", path.string() ) } );

	co_return *times;
}

[[nodiscard]] static runtime::Task< void > lowerStoredFileMtime(
	db::DBContext& db,
	const RecordID record_id,
	const filesystem::VerifiedRecordPath& stored,
	const std::optional< std::chrono::system_clock::time_point > source_time )
{
	if ( !source_time || stored.cluster().readonly() ) co_return;

	const auto path { stored.path() };
	const auto current { filesystem::getFileTimes( path ) };
	const bool moves_earlier { current && *source_time < current->mtime };
	if ( !moves_earlier ) co_return;

	const auto valid { stored.verifySync() };
	if ( !valid )
	{
		log::warn( "Skipped file time update for record {}: {}", record_id, valid.error() );
		co_return;
	}

	const auto file_times { mtimeOnly( *source_time ) };
	if ( ::utimensat( AT_FDCWD, path.c_str(), file_times.data(), 0 ) != 0 )
	{
		log::warn( "Could not set the modified time of {}: {}", path.string(), std::strerror( errno ) );
		co_return;
	}

	const auto lowered { filesystem::getFileTimes( path ) };
	if ( lowered ) co_await db::updateRecordFileTimes( db, record_id, *lowered );
}

[[nodiscard]] static runtime::Task< std::expected< void, ImportError > > storeRecordFile(
	db::DBContext& db,
	const RecordID record_id,
	const SHA256& sha256,
	const std::span< const std::byte > data,
	const ImportTarget& target,
	const std::optional< std::chrono::system_clock::time_point > source_time )
{
	db::DBBindings current_bindings {};
	current_bindings.bind( record_id );
	const auto current {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    cluster_id
					FROM file_info
					WHERE file_info.record_id = $1
				)SQL",
				std::move( current_bindings ) )
			.rows< std::optional< ClusterID > >()
	};
	std::optional< filesystem::ClusterInfo > current_cluster;
	if ( !current.empty() )
	{
		const auto id { std::get< 0 >( current.row( 0 ) ) };
		if ( id ) current_cluster = filesystem::ClusterManager::getInstance().find( *id );
	}
	if ( current_cluster && current_cluster->read_only )
	{
		auto valid { co_await storedFileIsValid( db, record_id, sha256 ) };
		if ( !valid ) co_return std::unexpected( std::move( valid.error() ) );
		if ( *valid ) co_return {};

		log::warn(
			"Record {} is stored in a read-only cluster but the file there is missing or corrupt. Storing it "
			"again elsewhere",
			record_id );
	}

	auto extension_e { co_await recordBestExtension( db, record_id ) };
	if ( !extension_e ) co_return std::unexpected( std::move( extension_e.error() ) );

	const auto valid_before_write { target.access.verifySync() };
	if ( !valid_before_write ) co_return std::unexpected( ImportError { 503, valid_before_write.error() } );

	auto written { co_await writeFileToCluster(
		target.access.root(), target.access.readonly(), sha256, data, *extension_e, source_time ) };
	if ( !written ) co_return std::unexpected( std::move( written.error() ) );

	db::DBBindings update_bindings {};
	update_bindings.bind( record_id );
	update_bindings.bind( target.id );
	update_bindings.bind( filesystem::toMicroseconds( written->mtime ) );
	update_bindings.bind( filesystem::toMicroseconds( written->btime ) );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
				UPDATE
				    file_info
				SET cluster_store_time = now(),
				    cluster_id = $2,
				    cluster_delete_time = NULL,
				    file_mtime = TIMESTAMP 'epoch' + $3::bigint * INTERVAL '1 microsecond',
				    file_ctime = TIMESTAMP 'epoch' + $4::bigint * INTERVAL '1 microsecond'
				WHERE record_id = $1
			)SQL",
			std::move( update_bindings ) )
		.result();

	co_return {};
}

runtime::Task< std::expected< ImportOutcome, ImportError > > importFile(
	const std::span< const std::byte > data,
	const std::optional< int > descriptor,
	const SHA256& sha256,
	std::string filename,
	const bool force_import,
	const std::optional< std::chrono::system_clock::time_point > source_time,
	db::DBContext& db )
{
	if ( data.empty() ) co_return std::unexpected( ImportError { 400, "No file data supplied" } );

	const auto existing_record { co_await httpapi::findRecord( sha256, db ) };
	if ( existing_record )
	{
		auto assigned { co_await filesystem::openRecordCluster( db, *existing_record ) };
		if ( !assigned ) co_return std::unexpected( ImportError { 503, assigned.error() } );
	}

	if ( !force_import )
	{
		if ( existing_record )
		{
			db::DBBindings ts_bindings {};
			ts_bindings.bind( *existing_record );
			const auto timestamps {
				co_await db
					.query(
						//language=postgresql
						R"SQL(
							SELECT
							    cluster_delete_time IS NULL,
							    extract(epoch FROM cluster_delete_time)::bigint
							FROM file_info
							WHERE record_id = $1
						)SQL",
						std::move( ts_bindings ) )
					.rows< bool, std::optional< std::int64_t > >()
			};

			if ( !timestamps.empty() )
			{
				const auto& [ delete_time_null, delete_epoch ] { timestamps.row( 0 ) };

				if ( !delete_time_null )
					co_return ImportOutcome {
						.status = Deleted, .record_id = *existing_record, .deleted_time = delete_epoch
					};

				auto path_e { co_await filesystem::findPresentRecordFilePath( db, *existing_record ) };
				if ( !path_e ) co_return std::unexpected( ImportError { 503, path_e.error() } );

				if ( *path_e )
				{
					co_await lowerStoredFileMtime( db, *existing_record, **path_e, source_time );
					co_return ImportOutcome { .status = Exists, .record_id = *existing_record };
				}
			}
		}
	}

	const auto mime_id { co_await mime::identifyMime( data, filename, descriptor ) };

	if ( mime_id == mime_ids::UNKNOWN && !force_import )
		co_return ImportOutcome { .status = Failed, .failure = UnknownMime };

	auto record_id_e { co_await httpapi::createRecord( sha256, db ) };
	if ( !record_id_e )
		co_return std::unexpected(
			ImportError { 500, std::format( "Failed to create a record for {}", sha256.hex() ) } );
	const auto record_id { *record_id_e };

	auto target_cluster_e { co_await findBestFolderForImport( db, record_id ) };
	if ( !target_cluster_e ) co_return std::unexpected( std::move( target_cluster_e.error() ) );

	db::DBBindings bindings {};
	bindings.bind( record_id );
	bindings.bind( mime_id );
	bindings.bind( static_cast< std::int64_t >( data.size() ) );
	bindings.bind( target_cluster_e->id );
	const auto timestamps {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					INSERT INTO file_info (record_id, mime_id, size, cluster_id, file_mtime)
					    VALUES ($1, $2, $3, $4, now())
					ON CONFLICT (record_id)
					    DO SELECT
					RETURNING
					    cluster_delete_time IS NULL,
					    cluster_store_time IS NULL,
					    extract(epoch FROM cluster_delete_time)::bigint
				)SQL",
				std::move( bindings ) )
			.rows< bool, bool, std::optional< std::int64_t > >()
	};

	const auto& [ delete_null, store_null, delete_epoch ] { timestamps.row( 0 ) };
	const bool delete_recorded { !delete_null };
	const bool store_recorded { !store_null };

	if ( delete_recorded && !force_import )
		co_return ImportOutcome { .status = Deleted, .record_id = record_id, .deleted_time = delete_epoch };

	std::optional< filesystem::VerifiedRecordPath > present_path {};
	if ( store_recorded )
	{
		auto present_e { co_await filesystem::findPresentRecordFilePath( db, record_id ) };
		if ( !present_e ) co_return std::unexpected( ImportError { 503, present_e.error() } );

		present_path = std::move( *present_e );
	}
	const bool store_confirmed { present_path.has_value() };

	const auto missing_record { co_await db::findMissingRecordForHash( db, sha256 ) };
	const bool should_store {
		( !delete_recorded && !store_recorded ) || force_import || ( !store_confirmed && store_recorded )
	};

	if ( should_store )
	{
		auto stored { co_await storeRecordFile( db, record_id, sha256, data, *target_cluster_e, source_time ) };
		if ( !stored ) co_return std::unexpected( std::move( stored.error() ) );

		if ( missing_record ) notifications::onFileFound( *missing_record );
	}
	else if ( present_path )
		co_await lowerStoredFileMtime( db, record_id, *present_path, source_time );

	auto scanned { co_await httpapi::parseAndStoreRecordMetadata( db, record_id ) };
	if ( !scanned ) log::warn( "importFile: failed to parse metadata for record {}", record_id );

	co_return ImportOutcome { .status = store_confirmed && !force_import ? Exists : Success, .record_id = record_id };
}

} // namespace idhan::imports
