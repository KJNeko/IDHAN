#pragma once

#include <folly/File.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "idhan/downloader/bindings/fetch/HostLanes.hpp"

namespace idhan::js::tests
{

class FetchHTTPFixture
{
	std::string_view m_benchmark_data;
	folly::File m_listener {};
	std::uint16_t m_port {};
	std::optional< std::string > m_old_no_proxy {};
	std::mutex m_gate_mutex {};
	std::condition_variable_any m_gate {};
	bool m_released {};
	bool m_large_buffered_sent {};
	std::atomic< int > m_rate_limit_hits {};
	std::vector< std::jthread > m_connections {};
	std::jthread m_acceptor {};

	void acceptConnections( std::stop_token stop );
	void serve( std::stop_token stop, int socket );

  public:

	explicit FetchHTTPFixture( std::string_view benchmark_data = {} );
	~FetchHTTPFixture();

	[[nodiscard]] std::string origin() const;
	[[nodiscard]] static network::HostLanes loopbackLanes( network::HostLanePolicy policy );
};

} // namespace idhan::js::tests
