#pragma once

#include <json/json.h>

#include <string>

#include "IDHANTypes.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{
class DBContext;

[[nodiscard]] runtime::Task<> replaceFileAnnotations(
	DBContext& db,
	RecordID record,
	std::string post_url,
	const Json::Value& annotations );

} // namespace idhan::db
