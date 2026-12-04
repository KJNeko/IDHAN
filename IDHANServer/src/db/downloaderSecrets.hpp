#pragma once

#include <json/json.h>

#include <string>
#include <vector>

#include "idhan/runtime/Task.hpp"

namespace idhan::db
{

class DBContext;

[[nodiscard]] runtime::Task< Json::Value > findDownloaderSecrets( DBContext& db, std::string hostname );
[[nodiscard]] runtime::Task< std::vector< std::string > > listDownloaderSecretHosts( DBContext& db );
[[nodiscard]] runtime::Task<> updateDownloaderSecrets( DBContext& db, Json::Value updates );

} // namespace idhan::db
