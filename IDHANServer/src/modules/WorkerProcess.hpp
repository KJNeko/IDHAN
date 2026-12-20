#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <coroutine>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "CallInput.hpp"
#include "ipc/Blob.hpp"
#include "ipc/Frame.hpp"
#include "ipc/Protocol.hpp"
#include "threading/IDHANTask.hpp"

namespace idhan::modules
{

class GeneratedOutput;

struct WorkerSettings
{
	std::filesystem::path runner {};
	std::filesystem::path library {};
	std::size_t pool_threads { 4 };
	std::size_t render_threads { 0 };
	std::chrono::milliseconds heartbeat_interval { 1000 };
	std::chrono::milliseconds liveness_grace { 5000 };
	std::chrono::seconds startup_timeout { 120 };
	std::chrono::seconds call_timeout { 300 };
	bool describe_only { false };
	std::filesystem::path generation_directory { "/var/tmp" };
	std::size_t generation_limit { 8ULL * 1024 * 1024 * 1024 };

	std::string log_level { "info" };

	std::string expected_signature {};
};

enum class Termination : std::uint8_t
{
	EXPECTED,
	TIMEOUT,
	FAILURE
};

struct CallOutcome
{
	bool ok { false };
	std::string error {};
	Json::Value body {};
	ipc::Blob blob {};

	bool worker_died { false };
};

struct InFlightInput
{
	std::shared_ptr< const CallInput > input {};
	MimeID mime_id { 0 };
	std::shared_ptr< GeneratedOutput > output {};
};

class WorkerProcess : public std::enable_shared_from_this< WorkerProcess >
{
  public:

	using CallbackHandler = std::function< void( std::shared_ptr< WorkerProcess >, ipc::Frame ) >;

  private:

	struct PendingCall
	{
		std::coroutine_handle<> continuation {};
		std::shared_ptr< CallOutcome > outcome {};
		std::chrono::steady_clock::time_point submitted { std::chrono::steady_clock::now() };
	};

	WorkerSettings m_settings;
	CallbackHandler m_on_callback;

	pid_t m_pid { -1 };
	ipc::UniqueFd m_socket {};
	ipc::UniqueFd m_wakeup {};

	ipc::FrameReader m_reader {};

	std::mutex m_write_mutex {};
	ipc::FrameWriter m_writer {};

	std::mutex m_calls_mutex {};
	std::unordered_map< std::uint64_t, PendingCall > m_calls {};
	std::unordered_map< std::uint64_t, InFlightInput > m_call_inputs {};
	using GeneratedInputs = std::unordered_map< std::uint64_t, std::shared_ptr< const CallInput > >;
	std::unordered_map< std::uint64_t, GeneratedInputs > m_generated {};
	std::atomic< std::uint64_t > m_next_call_id { 1 };

	std::atomic< bool > m_retiring { false };
	std::atomic< bool > m_alive { false };

	std::jthread m_io {};

	std::mutex m_manifest_mutex {};
	std::vector< ipc::ManifestEntry > m_manifest {};
	std::string m_signature {};
	bool m_manifest_seen { false };
	std::condition_variable m_manifest_ready {};
	std::vector< std::function< void() > > m_manifest_waiters {};

	std::atomic< std::size_t > m_rss_kb { 0 };
	std::atomic< std::size_t > m_active_calls { 0 };
	std::optional< std::chrono::steady_clock::time_point > m_ready_at {};
	std::chrono::steady_clock::time_point m_started_at {};
	std::atomic< std::chrono::steady_clock::time_point > m_last_heartbeat {};
	std::chrono::steady_clock::time_point m_last_activity {};

	void ioLoop( const std::stop_token& stop );
	void handleFrame( ipc::Frame&& frame );
	void finish( std::uint64_t call_id, CallOutcome outcome );
	void failAll( const std::string& reason, bool died );
	void checkLiveness();

	void terminate( const std::string& reason, Termination kind, std::chrono::milliseconds exit_grace );

	[[nodiscard]] std::expected< void, std::string > acceptManifest( const Json::Value& modules );
	void settleManifestWaiters();

	[[nodiscard]] bool addManifestWaiter( std::function< void() > waiter );

  public:

	WorkerProcess( WorkerSettings settings, CallbackHandler on_callback );

	//! \warning Must not run on the worker's own IO thread: joining it would be a self-join, and
	//!          EDEADLK out of a destructor aborts the process. Nothing that could hold the last
	//!          reference is ever resumed on the IO thread; see resumeContinuation().
	~WorkerProcess();

	WorkerProcess( const WorkerProcess& ) = delete;
	WorkerProcess& operator=( const WorkerProcess& ) = delete;
	WorkerProcess( WorkerProcess&& ) = delete;
	WorkerProcess& operator=( WorkerProcess&& ) = delete;

	[[nodiscard]] std::expected< void, std::string > start();

	void retire( const std::string& reason );
	void terminate( const std::string& reason, Termination kind = Termination::FAILURE );

	[[nodiscard]] bool alive() const { return m_alive.load(); }

	[[nodiscard]] std::size_t rssKb() const { return m_rss_kb.load(); }

	[[nodiscard]] std::size_t activeCalls() const { return m_active_calls.load(); }

	[[nodiscard]] std::chrono::steady_clock::time_point lastActivity();

	[[nodiscard]] std::vector< ipc::ManifestEntry > manifest();

	[[nodiscard]] std::string signature();

	[[nodiscard]] bool manifestSeen();

	[[nodiscard]] std::expected< std::vector< ipc::ManifestEntry >, std::string > awaitManifestSync(
		std::chrono::milliseconds timeout );

	[[nodiscard]] IDHANTask< std::expected< std::vector< ipc::ManifestEntry >, std::string > > awaitManifest(
		std::chrono::milliseconds timeout );

	[[nodiscard]] std::expected< void, std::string > post( const Json::Value& body, std::span< const int > fds = {} );

	[[nodiscard]] IDHANTask< std::shared_ptr< CallOutcome > > call(
		Json::Value body,
		std::shared_ptr< const CallInput > input );

	[[nodiscard]] bool rememberGenerated(
		std::uint64_t call_id,
		std::uint64_t ref,
		std::shared_ptr< const CallInput > input );
	[[nodiscard]] std::shared_ptr< const CallInput > generatedInput( std::uint64_t call_id, std::uint64_t ref );
	[[nodiscard]] std::expected< void, std::string > appendGenerated(
		std::uint64_t call_id,
		std::uint64_t offset,
		ipc::UniqueFd fd );

	[[nodiscard]] InFlightInput inputForCall( std::uint64_t call_id );
};

} // namespace idhan::modules
