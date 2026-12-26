#pragma once

#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan
{
class SHA256;
}

namespace idhan::db
{
class DBBindings;
class DBContext;
class DBTransaction;

runtime::Task<> writeTagMappings( DBContext& db, std::string sql, DBBindings bindings );

runtime::Task<> addRecordTagMappings(
	DBContext& db,
	RecordID record_id,
	const std::vector< TagID >& tag_ids,
	TagDomainID tag_domain_id );

[[nodiscard]] runtime::Task< std::optional< std::vector< RecordID > > > recordsForHashes(
	const std::vector< SHA256 >& hashes,
	DBContext& db );

[[nodiscard]] runtime::Task< std::optional< RecordID > > recordForHash( const SHA256& hash, DBContext& db );

[[nodiscard]] runtime::Task< std::expected< RecordID, std::string > > ensureRecord( const SHA256& hash, DBContext& db );

[[nodiscard]] runtime::Task< std::expected< RecordID, std::string > > ensureRecord(
	const SHA256& hash,
	DBTransaction& transaction );
} // namespace idhan::db
