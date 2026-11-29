#pragma once

#include <spdlog/common.h>

#include <chrono>
#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "idhan/downloader/bindings/fetch/NetworkStatus.hpp"

namespace idhan::downloader::tester
{

class RunStatus
{
  public:

	using Clock = std::chrono::steady_clock;

	enum class Stage
	{
		matching,
		probing,
		running,
		downloading,
		finished,
		failed,
	};

	struct ParserRun
	{
		std::string url;
		std::string parser {};
		std::string url_class {};
		Stage stage { Stage::matching };
		Clock::time_point started { Clock::now() };
		std::optional< Clock::time_point > ended {};
		std::string error {};
	};

	struct LogLine
	{
		spdlog::level::level_enum level;
		std::string text;
	};

	struct Position
	{
		std::size_t runs {};
		std::size_t logs {};
		std::size_t requests {};
	};

	struct Snapshot
	{
		std::size_t first_run {};
		std::size_t settled_runs {};
		std::vector< ParserRun > runs;
		std::vector< LogLine > logs;
		std::vector< network::NetworkStatus::Transfer > requests;
		std::size_t queued {};
		std::size_t imports {};
		std::optional< int > exit_code {};
		Clock::time_point started {};
	};

	[[nodiscard]] std::size_t begin( std::string url );
	void stage( std::size_t run, Stage stage, std::string parser = {}, std::string url_class = {} );
	void end( std::size_t run, Stage stage, std::string error = {} );
	void queue( std::size_t queued );
	void imported();
	void log( spdlog::level::level_enum level, std::string text );
	void request( network::NetworkStatus::Transfer transfer );
	void finish( int exit_code );
	[[nodiscard]] std::size_t imports() const;
	[[nodiscard]] Snapshot snapshot( Position from ) const;
	[[nodiscard]] std::vector< LogLine > logs() const;

  private:

	mutable std::mutex m_mutex {};
	Clock::time_point m_started { Clock::now() };
	std::vector< ParserRun > m_runs {};
	std::size_t m_settled_runs {};
	std::vector< LogLine > m_logs {};
	std::vector< network::NetworkStatus::Transfer > m_requests {};
	std::size_t m_queued {};
	std::size_t m_imports {};
	std::optional< int > m_exit_code {};
};

} // namespace idhan::downloader::tester
