#include "recordFilePath.hpp"

#include <cerrno>
#include <format>
#include <span>
#include <system_error>
#include <utility>

#include "PathHelpers.hpp"
#include "clusters/clusterIdentity.hpp"
#include "db/LookupCaches.hpp"
#include "db/fileInfo.hpp"
#include "idhan/SHA256.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/io/IOUring.hpp"

namespace idhan::filesystem
{

runtime::Task< std::expected< std::optional< VerifiedRecordPath >, std::string > > findRecordFilePath(
	db::DBContext& db,
	const RecordID record_id )
{
	auto hash { db::cache::recordHashes().lookup( record_id ) };
	db::DBBindings bindings {};
	bindings.bind( record_id );
	bindings.bind( hash.has_value() );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					-- Always read current storage state. Only load the immutable hash on a miss.
					SELECT fi.cluster_id,
					       CASE WHEN $2 THEN NULL ELSE (SELECT sha256 FROM records WHERE record_id = $1) END,
					       COALESCE(fi.extension, m.best_extension, '')
					FROM file_info fi
					         LEFT JOIN mime m USING (mime_id)
					WHERE fi.record_id = $1
					  AND fi.cluster_id IS NOT NULL;
				)SQL",
				std::move( bindings ) )
			.rows< ClusterID, std::optional< std::span< const std::byte > >, std::string >()
	};
	if ( rows.empty() ) co_return std::optional< VerifiedRecordPath > {};

	const auto& [ cluster_id, hash_bytes, extension ] { rows.row( 0 ) };
	if ( !hash )
	{
		hash = SHA256::fromBuffer( hash_bytes.value() );
		db::cache::recordHashes().insert( record_id, *hash );
	}

	auto cluster { co_await openCluster( db, cluster_id ) };
	if ( !cluster ) co_return std::unexpected( std::move( cluster.error() ) );

	co_return std::optional< VerifiedRecordPath > {
		std::in_place, std::move( *cluster ), getClusterRelativePath( *hash, extension ), cluster_id, *hash
	};
}

runtime::Task< std::expected< std::optional< VerifiedRecordPath >, std::string > > findPresentRecordFilePath(
	db::DBContext& db,
	const RecordID record_id,
	const MissingRecordPolicy missing )
{
	auto resolved { co_await findRecordFilePath( db, record_id ) };
	if ( !resolved || !*resolved ) co_return resolved;

	auto& location { **resolved };
	const auto status_e { co_await IOUring::getInstance().fileStatus( location.path() ) };
	if ( !status_e.has_value() && status_e.error() != -ENOENT && status_e.error() != -ENOTDIR )
	{
		(void)co_await location.close();
		co_return std::unexpected(
			std::format(
				"Cannot inspect record {}: {}",
				record_id,
				std::error_code { -status_e.error(), std::generic_category() }.message() ) );
	}

	// Recheck the marker before interpreting a missing file as a change to library state.
	const auto verified_e { co_await location.cluster().verify() };
	if ( !verified_e.has_value() )
	{
		(void)co_await location.close();
		co_return std::unexpected( verified_e.error() );
	}

	if ( !status_e.has_value() || !std::filesystem::is_regular_file( status_e.value() ) )
	{
		(void)co_await location.close();
		if ( missing == MissingRecordPolicy::detach )
			co_await db::detachMissingRecordFile( db, record_id, location.clusterId() );

		co_return std::optional< VerifiedRecordPath > {};
	}

	co_return resolved;
}

} // namespace idhan::filesystem
