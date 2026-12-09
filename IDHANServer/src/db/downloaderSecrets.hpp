#pragma once

#include <json/json.h>

#include <string>
#include <vector>

#include "idhan/runtime/Task.hpp"

namespace idhan::db
{

class DBContext;

//! An exact lookup returns null when the host has no row.
[[nodiscard]] runtime::Task< Json::Value > findDownloaderSecrets(
	DBContext& db,
	std::string hostname,
	bool exact = false );
[[nodiscard]] runtime::Task< std::vector< std::string > > listDownloaderSecretHosts( DBContext& db );
[[nodiscard]] runtime::Task<> updateDownloaderSecrets( DBContext& db, Json::Value updates );
[[nodiscard]] runtime::Task< bool > replaceDownloaderSecret(
	DBContext& db,
	std::string hostname,
	Json::Value expected,
	Json::Value replacement );

} // namespace idhan::db
