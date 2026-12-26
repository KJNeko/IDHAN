#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace idhan::network
{

struct HostLaneRate
{
	std::uint32_t requests { 1 };
	std::chrono::seconds window { 1 };
	bool spread {};
};

struct HostLaneRetry
{
	std::uint16_t code {};
	std::uint32_t count {};
	std::chrono::milliseconds wait {};
};

struct HostLanePolicy
{
	std::optional< HostLaneRate > rate {};
	std::uint32_t concurrency { 1 };
	std::optional< std::string > user_agent {};
	std::vector< HostLaneRetry > retries {};
};

} // namespace idhan::network
