#pragma once

#include <optional>
#include <string>
#include <vector>

#include "idhan/downloader/Session.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::downloader
{

struct DownloadSessionInfo
{
	DownloadSessionID id;
	std::string name;
	bool is_subscription {};
};

struct DownloadSessionStatus
{
	DownloadSessionInfo info;
	SessionProgress progress;
};

}

namespace idhan::db
{

class DBContext;
class DBTransaction;

struct PendingDownloadUrl
{
	DownloadSessionID session_id;
	downloader::SessionEntry entry;
};

[[nodiscard]] runtime::Task< downloader::DownloadSessionInfo > createDownloadSession(
	DBTransaction& transaction, std::optional< std::string > name, bool subscription );
[[nodiscard]] runtime::Task< std::optional< bool > > lockDownloadSession(
	DBTransaction& transaction, DownloadSessionID id );
[[nodiscard]] runtime::Task< DownloadSessionUrlID > addDownloadUrl(
	DBTransaction& transaction, DownloadSessionID id, const downloader::SessionEntry& entry );
runtime::Task<> removeDownloadSession( DBTransaction& transaction, DownloadSessionID id );
[[nodiscard]] runtime::Task< std::vector< downloader::DownloadSessionInfo > > listDownloadSessions( DBContext& db );
[[nodiscard]] runtime::Task< std::optional< downloader::DownloadSessionStatus > > downloadSessionStatus(
	DBContext& db, DownloadSessionID id );
[[nodiscard]] runtime::Task< std::vector< PendingDownloadUrl > > restoreDownloadQueue( DBContext& db );
[[nodiscard]] runtime::Task< Json::Value > readDownloadHosts( DBContext& db );
runtime::Task<> saveDownloadHosts( DBContext& db, Json::Value hosts );

[[nodiscard]] std::shared_ptr< downloader::SessionPersistence > downloadSessionPersistence(
	DBContext& db, DownloadSessionID id );

}
