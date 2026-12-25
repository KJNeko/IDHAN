#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "idhan/runtime/Task.hpp"

namespace idhan::db
{
class DBContext;

struct BandwidthCounters
{
	std::int64_t bytes_received {};
	std::int64_t requests {};
	std::int64_t redirects {};
	std::int64_t client_errors {};
	std::int64_t server_errors {};
	std::int64_t rate_limited {};
	std::int64_t transport_errors {};
	std::int64_t canceled {};
	std::int64_t duration_ms {};

	BandwidthCounters& operator+=( const BandwidthCounters& other )
	{
		bytes_received += other.bytes_received;
		requests += other.requests;
		redirects += other.redirects;
		client_errors += other.client_errors;
		server_errors += other.server_errors;
		rate_limited += other.rate_limited;
		transport_errors += other.transport_errors;
		canceled += other.canceled;
		duration_ms += other.duration_ms;
		return *this;
	}
};

using BandwidthLogs = std::map< std::int64_t, std::map< std::string, BandwidthCounters > >;

struct HostBandwidth
{
	std::string host;
	BandwidthCounters totals;
};

[[nodiscard]] runtime::Task<> storeBandwidth( DBContext& db, const BandwidthLogs& logs );
[[nodiscard]] runtime::Task< std::vector< HostBandwidth > > bandwidthTotals(
	DBContext& db,
	std::int64_t start,
	std::int64_t end );
} // namespace idhan::db
