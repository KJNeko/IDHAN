#pragma once

#include <json/json.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{
class DBContext;

struct SubscriptionRecommendation
{
	SubscriptionRecommendationID id;
	std::string generator;
	std::string origin;
	std::string parameters;
	std::optional< std::string > label;
	bool disabled;
	//! Newest first.
	std::vector< RecordID > record_ids;
};

//! Links the record to each recommendation, a list of {generator, origin, params, label?} objects.
[[nodiscard]] runtime::Task<> addSubscriptionRecommendations(
	DBContext& db,
	RecordID record,
	const Json::Value& recommendations );

//! Leaves out recommendations an existing subscription already covers. Most recommending records first.
[[nodiscard]] runtime::Task< std::vector< SubscriptionRecommendation > > subscriptionRecommendations(
	DBContext& db,
	bool include_disabled,
	std::int32_t limit );

//! False when no such recommendation exists.
[[nodiscard]] runtime::Task< bool > setSubscriptionRecommendationDisabled(
	DBContext& db,
	SubscriptionRecommendationID id,
	bool disabled );

} // namespace idhan::db
