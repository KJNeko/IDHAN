#pragma once

#include <json/json.h>

#include <string>
#include <vector>

#include "idhan/downloader/BrowserCookies.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{

class DBContext;

[[nodiscard]] runtime::Task<> updateDownloaderCookies( DBContext& db, Json::Value updates );
[[nodiscard]] runtime::Task< std::vector< downloader::BrowserCookie > > downloaderCookies(
	DBContext& db,
	std::string hostname );

} // namespace idhan::db
