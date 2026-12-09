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
	std::int64_t previous_download_count;
};

struct SubscriptionRunCounts
{
	DownloadSessionID session;
	SessionUrlID root_item;
	std::int64_t discovered_count;
	std::optional< std::int64_t > previous_download_count;
	std::string generator;
	std::string parameters;
};

struct SubscriptionAdmissionError
{
	std::int64_t next_run_at;
	std::string message;
};

struct FinishedSubscriptionRun
{
	DownloadSessionID session;
	SessionUrlID root_item;
	std::int64_t next_run_at;
	bool initial_sync_complete;
	bool dead;
	std::optional< std::string > error;
	std::int64_t discovered_count;
	std::int64_t previous_download_count;
	std::string generator;
	std::string parameters;
};

struct SubscriptionStatus
{
	SubscriptionID id;
	std::string parameters;
	bool enabled;
	bool dead;
	bool run_requested;
	bool initial_sync_complete;
	std::int64_t next_run_at;
	std::optional< DownloadSessionID > session_id;
	std::optional< std::int64_t > last_finished_at;
	std::optional< std::string > last_error;
	bool ready;
	std::int64_t record_count;
	std::vector< RecordID > record_ids;
};

struct SubscriptionGroupStatus
{
	SubscriptionGroupID id;
	std::string name;
	std::string generator;
	std::string origin;
	std::int64_t interval_seconds;
	std::int32_t target_files_per_check;
	std::int32_t max_running;
	std::int64_t idle_seconds;
	std::optional< std::int64_t > idle_until;
	bool enabled;
	std::vector< SubscriptionStatus > items;
};

struct NewSubscriptionGroup
{
	std::string name;
	std::string generator;
	std::string origin;
	std::int64_t interval_seconds;
	std::int32_t target_files_per_check;
	std::int32_t max_running;
	std::int64_t idle_seconds;
	bool enabled;
};

struct SubscriptionGroupChanges
{
	std::optional< std::string > name;
	std::optional< std::string > origin;
	std::optional< std::int64_t > interval_seconds;
	std::optional< std::int32_t > target_files_per_check;
	std::optional< std::int32_t > max_running;
	std::optional< std::int64_t > idle_seconds;
	std::optional< bool > enabled;
};

struct SubscriptionTarget
{
	std::string generator;
	std::string origin;
};

struct SubscriptionChanges
{
	std::optional< std::string > parameters;
	std::optional< bool > enabled;
};

enum class SubscriptionChange
{
	applied,
	missing,
	busy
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
	std::vector< SubscriptionID > running,
	std::vector< SubscriptionID > skipped );
[[nodiscard]] runtime::Task< std::vector< PendingDownloadWork > > startSubscriptionRun(
	DBTransaction& transaction,
	const DueSubscription& subscription,
	downloader::GeneratorInvocation invocation );
[[nodiscard]] runtime::Task< std::optional< SubscriptionAdmissionError > > failSubscriptionAdmission(
	DBTransaction& transaction,
	SubscriptionID id,
	std::string error );
[[nodiscard]] runtime::Task< std::vector< SubscriptionRunCounts > > subscriptionRunCounts(
	DBContext& db,
	std::vector< SessionUrlID > roots,
	bool include_previous_downloads );
[[nodiscard]] runtime::Task< std::optional< FinishedSubscriptionRun > > finishSubscriptionRun(
	DBContext& db,
	SubscriptionID id,
	std::chrono::days dead_after );
[[nodiscard]] runtime::Task< std::optional< std::int64_t > > subscriptionLastRun( DBContext& db, SubscriptionID id );
[[nodiscard]] runtime::Task< SubscriptionRunRequest > requestSubscriptionRun(
	DBContext& db,
	SubscriptionID id,
	bool force_sync );
[[nodiscard]] runtime::Task< std::vector< SubscriptionGroupStatus > > subscriptionStatus(
	DBContext& db,
	bool include_records = true,
	std::optional< std::vector< SubscriptionID > > affected = std::nullopt );
[[nodiscard]] runtime::Task< std::optional< std::vector< RecordID > > > subscriptionRecords(
	DBContext& db,
	SubscriptionID id );
[[nodiscard]] runtime::Task< std::optional< std::vector< DownloadSessionError > > > subscriptionErrors(
	DBContext& db,
	SubscriptionID id );

[[nodiscard]] runtime::Task< SubscriptionGroupID > createSubscriptionGroup( DBContext& db, NewSubscriptionGroup group );
[[nodiscard]] runtime::Task< bool > updateSubscriptionGroup(
	DBContext& db,
	SubscriptionGroupID id,
	SubscriptionGroupChanges changes );
[[nodiscard]] runtime::Task< DownloadRemoval > deleteSubscriptionGroup(
	DBContext& db,
	SubscriptionGroupID id,
	std::vector< SubscriptionID > running );
[[nodiscard]] runtime::Task< std::optional< SubscriptionTarget > > subscriptionGroupTarget(
	DBContext& db,
	SubscriptionGroupID id );
[[nodiscard]] runtime::Task< std::optional< SubscriptionTarget > > subscriptionTarget(
	DBContext& db,
	SubscriptionID id );
[[nodiscard]] runtime::Task< std::optional< SubscriptionID > > createSubscription(
	DBContext& db,
	SubscriptionGroupID group,
	std::string parameters,
	bool enabled );
[[nodiscard]] runtime::Task< SubscriptionChange > updateSubscription(
	DBContext& db,
	SubscriptionID id,
	SubscriptionChanges changes,
	std::vector< SubscriptionID > running );
[[nodiscard]] runtime::Task< DownloadRemoval > deleteSubscription(
	DBContext& db,
	SubscriptionID id,
	std::vector< SubscriptionID > running );

} // namespace idhan::db
