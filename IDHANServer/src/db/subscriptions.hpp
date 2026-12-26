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
	std::optional< std::int64_t > last_run {};
};

struct SubscriptionProgress
{
	DownloadSessionID session_id;
	SubscriptionID subscription_id;
	SessionUrlID run_id;
	std::int64_t done;
	std::int64_t total;
	std::int64_t failed;
};

[[nodiscard]] runtime::Task< std::vector< SubscriptionProgress > > liveSubscriptionProgress(
	DBContext& db,
	std::vector< DownloadSessionID > sessions );

struct SubscriptionRunCounts
{
	DownloadSessionID session;
	SessionUrlID root_item;
	std::int64_t discovered_count;
	std::int64_t imported_count;
	std::optional< std::int64_t > previous_download_count;
	std::string generator;
	std::string parameters;
	std::optional< std::int64_t > last_run {};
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
	std::int64_t imported_count;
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
	std::optional< double > seconds_per_post;
	std::optional< std::int64_t > rate_post_count;
	std::optional< std::int64_t > rate_window_seconds;
	std::optional< std::int64_t > last_imported_count;
	//! The newest post seen, in unix seconds; a subscription dies when this is too long ago.
	std::optional< std::int64_t > latest_post_at;
	bool ready;
	std::int64_t record_count;
	std::int64_t record_size_bytes;
	std::vector< RecordID > record_ids;
};

struct SubscriptionGroupStatus
{
	SubscriptionGroupID id;
	std::string name;
	std::string generator;
	std::string origin;
	std::int64_t interval_seconds;
	std::int64_t min_interval_seconds;
	std::int64_t max_interval_seconds;
	std::int32_t target_files_per_check;
	std::int32_t max_running;
	std::int64_t idle_seconds;
	std::int32_t death_post_count;
	std::int64_t death_period_seconds;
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
	std::int64_t min_interval_seconds;
	std::int64_t max_interval_seconds;
	std::int32_t target_files_per_check;
	std::int32_t max_running;
	std::int64_t idle_seconds;
	std::int32_t death_post_count;
	std::int64_t death_period_seconds;
	bool enabled;
};

struct SubscriptionGroupChanges
{
	std::optional< std::string > name;
	std::optional< std::string > origin;
	std::optional< std::int64_t > interval_seconds;
	std::optional< std::int64_t > min_interval_seconds;
	std::optional< std::int64_t > max_interval_seconds;
	std::optional< std::int32_t > target_files_per_check;
	std::optional< std::int32_t > max_running;
	std::optional< std::int64_t > idle_seconds;
	std::optional< std::int32_t > death_post_count;
	std::optional< std::int64_t > death_period_seconds;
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
	SubscriptionID id );
[[nodiscard]] runtime::Task< std::string > subscriptionCheckpoint( DBContext& db, SubscriptionID subscription );

[[nodiscard]] runtime::Task<> setSubscriptionCheckpoint( DBContext& db, SubscriptionID subscription, std::string json );

[[nodiscard]] runtime::Task< SubscriptionRunRequest > requestSubscriptionRun(
	DBContext& db,
	SubscriptionID id,
	bool force_sync );
[[nodiscard]] runtime::Task< std::vector< SubscriptionGroupStatus > > subscriptionStatus(
	DBContext& db,
	bool include_records = true,
	std::optional< std::vector< SubscriptionID > > affected = std::nullopt );
//! A subscription's records, newest first; with limit > 0, only that many.
[[nodiscard]] runtime::Task< std::optional< std::vector< RecordID > > > subscriptionRecords(
	DBContext& db,
	SubscriptionID id,
	std::int32_t limit = 0 );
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
