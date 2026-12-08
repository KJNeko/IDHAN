#pragma once

#include <cstdint>
#include <optional>
#include <simdjson.h>
#include <string>
#include <vector>

#include "RequestRate.hpp"

struct URLClassRetry
{
	explicit URLClassRetry( simdjson::dom::element json );

	std::uint16_t m_code {};
	std::uint32_t m_count {};
	std::optional< double > m_wait {};
};

struct URLClassHost
{
	explicit URLClassHost( simdjson::dom::element json );

	std::string name {};
	RequestRatePolicy m_request_rate {};
	std::optional< std::string > m_user_agent {};
	std::vector< URLClassRetry > m_retry {};
	std::optional< std::string > m_points_to {};
};
