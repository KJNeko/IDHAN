#pragma once

#include <json/json.h>

#include <functional>
#include <map>
#include <string>

#include "idhan/runtime/Task.hpp"

namespace idhan::db
{

class DBContext;

using DownloaderUserAgents = std::map< std::string, std::string, std::less<> >;

[[nodiscard]] runtime::Task< DownloaderUserAgents > downloaderUserAgents( DBContext& db );
[[nodiscard]] runtime::Task<> updateDownloaderUserAgents( DBContext& db, Json::Value updates );

} // namespace idhan::db
