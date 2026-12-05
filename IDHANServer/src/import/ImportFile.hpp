#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>

#include "IDHANTypes.hpp"
#include "codes/ImportCodes.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan
{
class SHA256;
}

namespace idhan::db
{
class DBContext;
}

namespace idhan::imports
{

//! Carries the HTTP status and message for an import failure.
struct ImportError
{
	std::uint16_t status {};
	std::string message {};
};

struct ImportOutcome
{
	ImportStatus status { Failed };
	RecordID record_id {};
	ImportFailureCode failure { UnknownReason };
	std::optional< std::int64_t > deleted_time {};
};

//! Imports already-buffered file bytes: dedupes on the hash, creates the record, writes the file
//! into a cluster and scans its metadata.
//! `descriptor` must contain `data` and remain valid until the task completes.
//! `source_time` is the earliest known time for the file. The stored file's mtime only ever moves earlier.
[[nodiscard]] runtime::Task< std::expected< ImportOutcome, ImportError > > importFile(
	std::span< const std::byte > data,
	std::optional< int > descriptor,
	const SHA256& sha256,
	std::string filename,
	bool force_import,
	std::optional< std::chrono::system_clock::time_point > source_time,
	db::DBContext& db );

} // namespace idhan::imports
