#pragma once

#include <chrono>
#include <optional>
#include <string>

#include "IDHANTypes.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{

class DBContext;

//! Returns the JSON text of a live entry and restarts its lifetime.
[[nodiscard]] runtime::Task< std::optional< std::string > > subscriptionValue(
	DBContext& db,
	SubscriptionID subscription,
	std::string key );

//! An empty lifetime keeps the entry until it is deleted.
[[nodiscard]] runtime::Task<> storeSubscriptionValue(
	DBContext& db,
	SubscriptionID subscription,
	std::string key,
	std::string json,
	std::optional< std::chrono::seconds > lifetime );

[[nodiscard]] runtime::Task< bool > eraseSubscriptionValue(
	DBContext& db,
	SubscriptionID subscription,
	std::string key );

} // namespace idhan::db
