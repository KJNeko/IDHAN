#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "db/downloadSessions.hpp"

namespace idhan::db
{

struct DueSubscription
{
	SubscriptionID id;
	std::string generator;
	std::string origin;
	std::string parameters;
	std::optional< DownloadSessionID > session_id;
	bool initial_sync_complete;
};

struct SubscriptionStatus
{
	SubscriptionID id;
	std::string parameters;
	bool enabled;
	bool dead;
	bool run_requested;
	std::int64_t next_run_at;
	std::optional< DownloadSessionID > session_id;
	std::optional< std::int64_t > last_finished_at;
	std::optional< std::string > last_error;
	std::vector< RecordID > record_ids;
};

struct SubscriptionGroupStatus
{
	SubscriptionGroupID id;
	std::string name;
	std::string generator;
	bool enabled;
	std::vector< SubscriptionStatus > items;
};

enum class SubscriptionRunRequest
{
	accepted,
	missing,
	disabled,
	unavailable
};

[[nodiscard]] runtime::Task< std::optional< DueSubscription > > nextSubscription(
	DBTransaction& transaction,
	std::vector< SubscriptionID > running );
[[nodiscard]] runtime::Task< std::vector< PendingDownloadWork > > startSubscriptionRun(
	DBTransaction& transaction,
	const DueSubscription& subscription,
	downloader::GeneratorInvocation invocation );
[[nodiscard]] runtime::Task<> failSubscriptionAdmission(
	DBTransaction& transaction,
	SubscriptionID id,
	std::string error );
[[nodiscard]] runtime::Task<> finishSubscriptionRun( DBContext& db, SubscriptionID id, std::chrono::days dead_after );
[[nodiscard]] runtime::Task< SubscriptionRunRequest > requestSubscriptionRun(
	DBContext& db,
	SubscriptionID id,
	bool force_sync );
[[nodiscard]] runtime::Task< std::vector< SubscriptionGroupStatus > > subscriptionStatus( DBContext& db );
[[nodiscard]] runtime::Task< std::optional< std::vector< DownloadSessionError > > > subscriptionErrors(
	DBContext& db,
	SubscriptionID id );

} // namespace idhan::db
