#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace idhan::network
{

struct HostLaneRate
{
	std::uint32_t requests { 1 };
	std::chrono::seconds window { 1 };
	bool spread {};
};

struct HostLanePolicy
{
	std::optional< HostLaneRate > rate {};
	std::uint32_t concurrency { 1 };
	std::optional< std::string > user_agent {};
};

} // namespace idhan::network
