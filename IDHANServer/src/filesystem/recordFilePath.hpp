#pragma once

#include <expected>
#include <optional>
#include <string>

#include "IDHANTypes.hpp"
#include "VerifiedRecordPath.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{
class DBContext;
}

namespace idhan::filesystem
{

enum class MissingRecordPolicy
{
	detach, //< Removes the cluster record if found missing
	keep //< Keeps the cluster record if found missing
};

[[nodiscard]] runtime::Task< std::expected< std::optional< VerifiedRecordPath >, std::string > > findRecordFilePath(
	db::DBContext& db,
	RecordID record_id );

[[nodiscard]] runtime::Task< std::expected< std::optional< VerifiedRecordPath >, std::string > >
	findPresentRecordFilePath(
		db::DBContext& db,
		RecordID record_id,
		MissingRecordPolicy missing = MissingRecordPolicy::detach );

} // namespace idhan::filesystem
