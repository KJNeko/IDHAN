#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "HostLanePolicy.hpp"

namespace idhan::network
{

struct NetworkStatus
{
	using Clock = std::chrono::steady_clock;

	struct Lane
	{
		std::string key;
		HostLanePolicy policy;
		std::uint32_t active {};
		std::size_t queued {};
		bool saturated {};
		Clock::time_point ready_at {};
		Clock::time_point paused_until {};
		Clock::duration backoff {};
	};

	struct Transfer
	{
		enum class State
		{
			queued,
			active,
			finished,
			failed,
		};

		std::string url;
		std::string lane;
		State state { State::queued };
		long status {};
		std::int64_t received {};
		std::optional< std::int64_t > expected {};
		std::int64_t bytes_per_second {};
		Clock::time_point since {};
		Clock::time_point ended {};
		std::string error {};
	};

	Clock::time_point taken { Clock::now() };
	std::vector< Lane > lanes {};
	std::vector< Transfer > transfers {};
};

} // namespace idhan::network
