#pragma once

#include <json/json.h>

#include <optional>
#include <string>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{

class DBContext;

struct PendingDownloadUrl
{
	DownloadSessionID session;
	SessionUrlID id;
	std::string url;
	std::optional< SessionUrlID > parent;
	Json::Value tags;
};

struct NewDownloadSession
{
	DownloadSessionID id;
	std::string name;
	std::vector< PendingDownloadUrl > urls;
};

struct LearnedDownloadHost
{
	std::string parser;
	std::string origin;
	std::string url_class;
};

[[nodiscard]] runtime::Task< std::vector< LearnedDownloadHost > > learnedDownloadHosts( DBContext& db );
[[nodiscard]] runtime::Task<> saveLearnedDownloadHost( DBContext& db, LearnedDownloadHost host );

[[nodiscard]] runtime::Task< NewDownloadSession > createDownloadSession(
	DBContext& db,
	std::optional< std::string > name,
	std::vector< std::string > urls );
[[nodiscard]] runtime::Task< std::vector< PendingDownloadUrl > > pendingDownloadUrls( DBContext& db );
[[nodiscard]] runtime::Task< PendingDownloadUrl > addFollowedDownloadUrl(
	DBContext& db,
	DownloadSessionID session,
	SessionUrlID parent,
	std::string url,
	Json::Value tags );
[[nodiscard]] runtime::Task<> finishDownloadUrl(
	DBContext& db,
	DownloadSessionID session,
	SessionUrlID id,
	std::optional< std::string > error );

}
