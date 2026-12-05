#pragma once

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
};

struct SubscriptionStatus
{
	SubscriptionID id;
	std::string group;
	std::string generator;
	std::string parameters;
	bool enabled;
	bool dead;
	bool run_requested;
	std::int64_t next_run_at;
	std::optional< DownloadSessionID > session_id;
	std::optional< std::int64_t > last_finished_at;
	std::optional< std::string > last_error;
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
[[nodiscard]] runtime::Task<> finishSubscriptionRun( DBContext& db, SubscriptionID id );
[[nodiscard]] runtime::Task< SubscriptionRunRequest > requestSubscriptionRun( DBContext& db, SubscriptionID id );
[[nodiscard]] runtime::Task< std::vector< SubscriptionStatus > > subscriptionStatus( DBContext& db );

} // namespace idhan::db
