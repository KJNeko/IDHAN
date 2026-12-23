#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "IDHANTypes.hpp"
#include "filesystem/PathHelpers.hpp"
#include "idhan/SHA256.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{
class DBContext;
class DBTransaction;

runtime::Task<> preloadMimes( DBContext& db );
[[nodiscard]] std::span< const MimeID > preloadedMimeIds();
[[nodiscard]] runtime::Task< std::optional< std::string > > mimeName( DBContext& db, MimeID mime_id );

struct UrlRecordLookup
{
	std::optional< std::string > type {};
	bool previously_imported {};
	std::vector< RecordID > stored_record_ids {};
};

[[nodiscard]] runtime::Task< UrlRecordLookup > recordsForUrl( DBContext& db, std::string url );

struct RecordFileState
{
	RecordID record_id;
	std::optional< ClusterID > cluster_id;
	std::optional< MimeID > mime_id;
	std::optional< std::string > extension;
	std::optional< std::string > best_extension;
	std::optional< std::int64_t > size;
	std::optional< std::int64_t > mtime_us;
	std::optional< std::int64_t > btime_us;
	bool stored;
	bool has_metadata;
};

struct ClusterRecordFile
{
	RecordID record_id;
	SHA256 hash;
	std::string extension;
};

[[nodiscard]] runtime::Task< std::optional< RecordFileState > > findRecordFileState(
	DBContext& db,
	const SHA256& hash );

struct UrlFileStatus
{
	SHA256 hash;
	bool deleted;
};

[[nodiscard]] runtime::Task< std::vector< UrlFileStatus > > fileStatusesForUrls(
	DBContext& db,
	std::vector< std::string > urls );

[[nodiscard]] runtime::Task< std::optional< RecordID > > findMissingRecordForHash( DBContext& db, const SHA256& hash );

[[nodiscard]] runtime::Task< bool > isRecordFileMissing( DBContext& db, RecordID record_id );

[[nodiscard]] runtime::Task< std::optional< std::string > > bestMimeExtension( DBContext& db, MimeID mime_id );

[[nodiscard]] runtime::Task< void > storeRecordFileInfo(
	DBContext& db,
	RecordID record_id,
	ClusterID cluster_id,
	std::int64_t size,
	std::optional< MimeID > mime_id,
	std::string extension,
	filesystem::FileTimes times );

[[nodiscard]] runtime::Task< void > updateRecordFileTimes(
	DBTransaction& transaction,
	RecordID record_id,
	filesystem::FileTimes times );

[[nodiscard]] runtime::Task< std::vector< ClusterRecordFile > > clusterRecordFiles(
	DBContext& db,
	ClusterID cluster_id,
	RecordID after_record_id,
	std::int32_t limit );

[[nodiscard]] runtime::Task< void > detachMissingRecordFile( DBContext& db, RecordID record_id, ClusterID cluster_id );
} // namespace idhan::db
