#include "WorkerProcess.hpp"

#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/thread_factory/NamedThreadFactory.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <poll.h>
#include <ranges>
#include <signal.h>
#include <span>
#include <unistd.h>

#include "GeneratedOutput.hpp"
#include "logging/log.hpp"

namespace idhan::modules
{

constexpr int CHILD_CHANNEL_FD { 3 };

constexpr std::chrono::milliseconds CHANNEL_CLOSED_EXIT_GRACE { 1000 };
constexpr std::chrono::milliseconds EXIT_POLL_INTERVAL { 10 };

static std::string describeExit( const int status, const bool killed_by_server )
{
	if ( WIFEXITED( status ) )
	{
		const int code { WEXITSTATUS( status ) };

		switch ( code )
		{
			case 126:
				return "exited with status 126: setting up the child before exec failed";
			case 127:
				return "exited with status 127: the module runner could not be executed";
			default:
				return std::format( "exited with status {}", code );
		}
	}

	if ( !WIFSIGNALED( status ) ) return std::format( "ended with wait status {:#x}", status );

	const int signal { WTERMSIG( status ) };
	if ( killed_by_server ) return "was killed by the server";

	const std::string_view sender_hint {
		signal == SIGKILL ? " sent from outside the server; check the kernel log for the OOM killer" : ""
	};
	const std::string_view core_hint { WCOREDUMP( status ) ? ", core dumped" : "" };

	const char* abbreviation { ::sigabbrev_np( signal ) };
	if ( abbreviation == nullptr ) return std::format( "died on signal {}{}{}", signal, sender_hint, core_hint );

	return std::format( "died on SIG{} ({}){}{}", abbreviation, ::sigdescr_np( signal ), sender_hint, core_hint );
}

void resumeContinuation( std::coroutine_handle<> continuation )
{
	if ( !continuation ) return;

	// A continuation can release the last worker owner. Run it off the IO thread so
	// destruction can join that thread before freeing the state ioLoop still uses.
	static folly::CPUThreadPoolExecutor executor {
		2, std::make_shared< folly::NamedThreadFactory >( "module-resume" )
	};
	executor.add( [ continuation ] { continuation.resume(); } );
}

WorkerProcess::WorkerProcess( WorkerSettings settings, CallbackHandler on_callback ) :
  m_settings( std::move( settings ) ),
  m_on_callback( std::move( on_callback ) )
{}

WorkerProcess::~WorkerProcess()
{
	terminate( "worker owner destroyed", Termination::EXPECTED );

	if ( m_io.joinable() )
	{
		m_io.request_stop();
		if ( m_wakeup )
		{
			const std::uint64_t one { 1 };
			[[maybe_unused]] const auto ignored { ::write( m_wakeup.get(), &one, sizeof( one ) ) };
		}
		m_io.join();
	}
}

std::expected< void, std::string > WorkerProcess::start()
{
	auto channel { ipc::createChannel() };
	if ( !channel ) return std::unexpected( channel.error() );

	ipc::UniqueFd wakeup { ::eventfd( 0, EFD_CLOEXEC | EFD_NONBLOCK ) };
	if ( !wakeup ) return std::unexpected( std::format( "eventfd failed: {}", std::strerror( errno ) ) );

	const auto pool_threads { std::to_string( m_settings.pool_threads ) };
	const auto render_threads { std::to_string( m_settings.render_threads ) };
	const auto heartbeat { std::to_string( m_settings.heartbeat_interval.count() ) };
	const auto library { m_settings.library.string() };
	const auto runner { m_settings.runner.string() };
	const auto child_fd { std::to_string( CHILD_CHANNEL_FD ) };
	const auto log_level { m_settings.log_level };
	const bool describe_only { m_settings.describe_only };
#ifdef IDHAN_HARDEN
	constexpr bool harden_workers { true };
#else
	constexpr bool harden_workers { false };
#endif

	const int child_end { channel->second.get() };

	const pid_t parent_pid { ::getpid() };
	sigset_t shutdown_signals {};
	sigemptyset( &shutdown_signals );
	sigaddset( &shutdown_signals, SIGINT );
	sigaddset( &shutdown_signals, SIGTERM );

	const pid_t pid { ::fork() };
	if ( pid < 0 ) return std::unexpected( std::format( "fork failed: {}", std::strerror( errno ) ) );

	if ( pid == 0 )
	{
		if ( ::sigprocmask( SIG_UNBLOCK, &shutdown_signals, nullptr ) < 0 ) ::_exit( 126 );

		if ( child_end == CHILD_CHANNEL_FD )
		{
			if ( ::fcntl( CHILD_CHANNEL_FD, F_SETFD, 0 ) < 0 ) ::_exit( 126 );
		}
		else if ( ::dup2( child_end, CHILD_CHANNEL_FD ) < 0 )
		{
			::_exit( 126 );
		}

		if ( ::close_range( CHILD_CHANNEL_FD + 1, ~0U, 0 ) < 0 ) ::_exit( 126 );

		if ( ::prctl( PR_SET_DUMPABLE, 1, 0, 0, 0 ) < 0 ) ::_exit( 126 );

		if ( ::prctl( PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0 ) < 0 ) ::_exit( 126 );

		if ( ::prctl( PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0 ) < 0 ) ::_exit( 126 );

		if ( ::getppid() != parent_pid ) ::_exit( 0 );

		if ( harden_workers )
		{
			const rlimit no_core { .rlim_cur = 0, .rlim_max = 0 };
			if ( ::setrlimit( RLIMIT_CORE, &no_core ) < 0 ) ::_exit( 126 );
		}

		if ( describe_only )
			::execl(
				runner.c_str(),
				runner.c_str(),
				"--library",
				library.c_str(),
				"--socket-fd",
				child_fd.c_str(),
				"--log-level",
				log_level.c_str(),
				"--describe",
				static_cast< char* >( nullptr ) );
		else
			::execl(
				runner.c_str(),
				runner.c_str(),
				"--library",
				library.c_str(),
				"--socket-fd",
				child_fd.c_str(),
				"--pool-threads",
				pool_threads.c_str(),
				"--render-threads",
				render_threads.c_str(),
				"--heartbeat-ms",
				heartbeat.c_str(),
				"--log-level",
				log_level.c_str(),
				static_cast< char* >( nullptr ) );

		::_exit( 127 );
	}

	m_pid = pid;
	m_socket = std::move( channel->first );
	m_wakeup = std::move( wakeup );

	auto configured { ipc::setNonBlocking( m_socket.get() ) };
	if ( !configured )
	{
		::kill( m_pid, SIGKILL );
		[[maybe_unused]] int status { 0 };
		[[maybe_unused]] const auto reaped { ::waitpid( m_pid, &status, 0 ) };
		m_pid = -1;
		return std::unexpected( configured.error() );
	}

	m_alive.store( true );
	m_started_at = std::chrono::steady_clock::now();
	m_last_heartbeat = m_started_at;
	m_last_activity = m_started_at;

	m_io = std::jthread( [ this ]( const std::stop_token& stop ) { ioLoop( stop ); } );

	if ( m_settings.describe_only )
		log::debug( "Interrogating module library {}", m_settings.library.string() );
	else
		log::info( "Started module {}", m_settings.library.string() );

	return {};
}

void WorkerProcess::ioLoop( const std::stop_token& stop )
{
	while ( !stop.stop_requested() && m_alive.load() )
	{
		std::expected< bool, std::string > queue_drained {};
		{
			const std::lock_guard< std::mutex > guard { m_write_mutex };
			queue_drained = m_writer.drain( m_socket.get() );
		}

		if ( !queue_drained )
		{
			terminate( queue_drained.error(), Termination::FAILURE, CHANNEL_CLOSED_EXIT_GRACE );
			return;
		}

		const bool want_write { !*queue_drained };

		auto frames { m_reader.read( m_socket.get() ) };
		if ( !frames )
		{
			terminate( frames.error(), Termination::FAILURE, CHANNEL_CLOSED_EXIT_GRACE );
			return;
		}

		for ( auto& frame : *frames )
		{
			handleFrame( std::move( frame ) );
			if ( !m_alive.load() ) return;
		}

		if ( m_reader.atEof() )
		{
			const bool announced_and_done { m_settings.describe_only && manifestSeen() };
			const bool expected { announced_and_done || m_retiring.load() };

			terminate(
				announced_and_done ? "interrogator finished announcing" : "worker closed the channel",
				expected ? Termination::EXPECTED : Termination::FAILURE,
				CHANNEL_CLOSED_EXIT_GRACE );
			return;
		}

		checkLiveness();

		std::array< pollfd, 2 > waiting {
			{ { .fd = m_socket.get(),
			    .events = static_cast< short >( POLLIN | ( want_write ? POLLOUT : 0 ) ),
			    .revents = 0 },
			  { .fd = m_wakeup.get(), .events = POLLIN, .revents = 0 } }
		};

		// Capped so the liveness check still happens on an otherwise silent channel.
		const int ready { ::poll( waiting.data(), waiting.size(), 200 ) };

		if ( ready < 0 && errno != EINTR )
		{
			terminate( std::format( "poll on the worker channel failed: {}", std::strerror( errno ) ) );
			return;
		}

		if ( ( waiting[ 1 ].revents & POLLIN ) != 0 )
		{
			std::uint64_t drained { 0 };
			[[maybe_unused]] const auto ignored { ::read( m_wakeup.get(), &drained, sizeof( drained ) ) };
		}
	}
}

void WorkerProcess::handleFrame( ipc::Frame&& frame )
{
	const auto reject = [ this ]( std::string_view reason )
	{ terminate( std::format( "worker for {} sent an invalid message: {}", m_settings.library.string(), reason ) ); };

	if ( !frame.body.isObject() )
	{
		reject( "frame body was not an object" );
		return;
	}

	const auto type { ipc::fromWire< ipc::MessageType >( frame.body[ ipc::field::TYPE ] ) };
	if ( !type )
	{
		reject( "unknown message type" );
		return;
	}

	switch ( *type )
	{
		case ipc::MessageType::MANIFEST:
			{
				if ( auto accepted { acceptManifest( frame.body[ ipc::field::MODULES ] ) }; !accepted )
				{
					reject( accepted.error() );
					return;
				}

				settleManifestWaiters();
				m_manifest_ready.notify_all();

				return;
			}
		case ipc::MessageType::HEARTBEAT:
			{
				if ( !frame.fds.empty() || !frame.body[ ipc::field::RSS_KB ].isUInt64()
				     || !frame.body[ ipc::field::ACTIVE_CALLS ].isUInt64() )
				{
					reject( "heartbeat has invalid fields or descriptors" );
					return;
				}
				m_rss_kb.store( frame.body[ ipc::field::RSS_KB ].asUInt64() );
				m_active_calls.store( frame.body[ ipc::field::ACTIVE_CALLS ].asUInt64() );
				m_last_heartbeat = std::chrono::steady_clock::now();
				// Older runners did not distinguish startup from execution.
				if ( !m_ready_at && frame.body.get( ipc::field::READY, true ) == Json::Value( true ) )
					m_ready_at = m_last_heartbeat.load();
				return;
			}
		case ipc::MessageType::RESULT:
			{
				if ( !frame.body[ ipc::field::CALL_ID ].isUInt64() || !frame.body[ ipc::field::OK ].isBool()
				     || ( frame.body.isMember( ipc::field::ERROR ) && !frame.body[ ipc::field::ERROR ].isString() ) )
				{
					reject( "result has invalid fields" );
					return;
				}
				if ( !frame.body[ ipc::field::OK ].asBool() && !frame.body[ ipc::field::ERROR ].isString() )
				{
					reject( "failed result has no error string" );
					return;
				}
				if ( frame.fds.size() > 1 )
				{
					reject( "result has more than one descriptor" );
					return;
				}
				const std::uint64_t call_id { frame.body[ ipc::field::CALL_ID ].asUInt64() };

				CallOutcome outcome {};
				outcome.ok = frame.body[ ipc::field::OK ].asBool();
				outcome.error = frame.body[ ipc::field::ERROR ].asString();
				outcome.body = std::move( frame.body );

				if ( !frame.fds.empty() )
				{
					auto adopted { ipc::Blob::adoptSealed( std::move( frame.fds.front() ) ) };
					if ( adopted )
						outcome.blob = std::move( *adopted );
					else if ( outcome.ok )
					{
						outcome.ok = false;
						outcome.error = adopted.error();
					}
				}

				finish( call_id, std::move( outcome ) );
				return;
			}
		case ipc::MessageType::RELEASE_GENERATED:
			{
				const auto& call { frame.body[ ipc::field::CALL_ID ] };
				const auto& ref { frame.body[ ipc::field::GENERATED_REF ] };
				if ( !call.isUInt64() || !ref.isUInt64() || !frame.fds.empty() )
				{
					reject( "invalid generated file release" );
					return;
				}
				const std::lock_guard guard { m_calls_mutex };
				const auto found { m_generated.find( call.asUInt64() ) };
				if ( found != m_generated.end() ) found->second.erase( ref.asUInt64() );
				return;
			}
		case ipc::MessageType::CALLBACK:
			{
				const auto kind { ipc::fromWire< ipc::CallbackKind >( frame.body[ ipc::field::KIND ] ) };
				const auto& input_ref { frame.body[ ipc::field::INPUT_REF ] };
				const auto& generated { frame.body[ ipc::field::GENERATED_REF ] };
				const bool referenced { input_ref.isUInt64() || generated.isUInt64() };
				if ( !frame.body[ ipc::field::CALLBACK_ID ].isUInt64() || !kind
				     || !frame.body[ ipc::field::CALL_ID ].isUInt64()
				     || ( !generated.isNull() && ( !generated.isUInt64() || !input_ref.isNull() ) )
				     || ( *kind == ipc::CallbackKind::APPEND_GENERATED
				          && ( referenced || !frame.body[ ipc::field::CHUNK_OFFSET ].isUInt64() ) )
				     || !frame.body[ ipc::field::DEPTH ].isUInt() || ( !input_ref.isNull() && !input_ref.isUInt64() )
				     || ( referenced ? !frame.fds.empty() : frame.fds.size() != 1 ) )
				{
					reject( "callback has invalid fields or descriptors" );
					return;
				}
				if ( m_on_callback ) m_on_callback( shared_from_this(), std::move( frame ) );
				return;
			}
		case ipc::MessageType::CALL:
			[[fallthrough]];
		case ipc::MessageType::CALLBACK_RESULT:
			[[fallthrough]];
		case ipc::MessageType::RECLAIM:
			[[fallthrough]];
		case ipc::MessageType::SHUTDOWN:
			log::warn( "Worker for {} sent a worker-bound message", m_settings.library.string() );
			return;
	}
}

void WorkerProcess::finish( const std::uint64_t call_id, CallOutcome outcome )
{
	PendingCall pending {};
	{
		const std::lock_guard< std::mutex > guard { m_calls_mutex };
		const auto found { m_calls.find( call_id ) };
		if ( found == m_calls.end() ) return;

		pending = std::move( found->second );
		m_calls.erase( found );
		m_last_activity = std::chrono::steady_clock::now();
	}

	*pending.outcome = std::move( outcome );

	resumeContinuation( pending.continuation );
}

void WorkerProcess::failAll( const std::string& reason, const bool died )
{
	std::vector< PendingCall > pending {};
	{
		const std::lock_guard< std::mutex > guard { m_calls_mutex };
		for ( auto& call : m_calls | std::views::values ) pending.emplace_back( std::move( call ) );
		m_calls.clear();
	}

	for ( auto& call : pending )
	{
		call.outcome->ok = false;
		call.outcome->error = reason;
		call.outcome->worker_died = died;

		resumeContinuation( call.continuation );
	}
}

void WorkerProcess::checkLiveness()
{
	const auto now { std::chrono::steady_clock::now() };
	if ( !m_settings.describe_only && !m_ready_at && now - m_started_at > m_settings.startup_timeout )
	{
		terminate( "module startup timed out", Termination::TIMEOUT );
		return;
	}

	if ( m_ready_at )
	{
		std::optional< std::uint64_t > expired {};
		{
			const std::lock_guard guard { m_calls_mutex };
			for ( const auto& [ id, call ] : m_calls )
			{
				if ( now - std::max( *m_ready_at, call.submitted ) <= m_settings.call_timeout ) continue;
				expired = id;
				break;
			}
		}
		if ( expired )
		{
			terminate( std::format( "module call {} timed out", *expired ), Termination::TIMEOUT );
			return;
		}
	}

	const auto silence { now - m_last_heartbeat.load() };

	if ( silence > m_settings.liveness_grace )
		terminate(
			std::format(
				"worker for {} missed heartbeats for {}ms",
				m_settings.library.string(),
				std::chrono::duration_cast< std::chrono::milliseconds >( silence ).count() ) );
}

void WorkerProcess::terminate( const std::string& reason, const Termination kind )
{
	terminate( reason, kind, std::chrono::milliseconds { 0 } );
}

void WorkerProcess::terminate(
	const std::string& reason,
	const Termination kind,
	const std::chrono::milliseconds exit_grace )
{
	if ( !m_alive.exchange( false ) ) return;

	// Ordered so the notify comes after m_manifest_mutex has been taken and released: a waiter that
	// read m_alive before it was cleared is holding that mutex, so it cannot miss the wake-up.
	settleManifestWaiters();
	m_manifest_ready.notify_all();

	const auto library { m_settings.library.string() };

	if ( kind != Termination::EXPECTED )
	{
		std::size_t waiting_calls { 0 };
		{
			const std::lock_guard< std::mutex > guard { m_calls_mutex };
			waiting_calls = m_calls.size();
		}

		const auto now { std::chrono::steady_clock::now() };
		const std::chrono::duration< double > uptime { now - m_started_at };
		const auto silence { std::chrono::duration_cast< std::chrono::milliseconds >( now - m_last_heartbeat.load() ) };

		log::warn(
			"Terminating module worker for {} (pid {}): {}; up {:.1f}s, last heartbeat {}ms ago reported {} KiB "
			"resident and {} active calls, {} calls waiting on it",
			library,
			m_pid,
			reason,
			uptime.count(),
			silence.count(),
			m_rss_kb.load(),
			m_active_calls.load(),
			waiting_calls );
	}
	else
	{
		log::debug( "Retiring module worker for {}: {}", library, reason );
	}

	if ( m_pid > 0 )
	{
		int status { 0 };

		// The channel closes while the worker is still exiting; give it time to finish so the wait
		// status is its own and not the SIGKILL below.
		const auto deadline { std::chrono::steady_clock::now() + exit_grace };
		pid_t reaped { ::waitpid( m_pid, &status, WNOHANG ) };
		while ( reaped == 0 && std::chrono::steady_clock::now() < deadline )
		{
			std::this_thread::sleep_for( EXIT_POLL_INTERVAL );
			reaped = ::waitpid( m_pid, &status, WNOHANG );
		}

		const bool still_running { reaped == 0 };
		if ( still_running )
		{
			::kill( m_pid, SIGKILL );

			reaped = ::waitpid( m_pid, &status, 0 );
			while ( reaped < 0 && errno == EINTR ) reaped = ::waitpid( m_pid, &status, 0 );
		}

		if ( reaped != m_pid )
		{
			log::warn(
				"Could not collect the exit status of the module worker for {} (pid {}): {}",
				library,
				m_pid,
				std::strerror( errno ) );
		}
		else
		{
			const bool killed_by_server { still_running && WIFSIGNALED( status ) && WTERMSIG( status ) == SIGKILL };
			const bool clean_exit { WIFEXITED( status ) && WEXITSTATUS( status ) == 0 };
			const bool unremarkable { killed_by_server || clean_exit };
			const auto description { describeExit( status, killed_by_server ) };

			if ( kind == Termination::FAILURE || !unremarkable )
				log::warn( "Module worker for {} (pid {}) {}", library, m_pid, description );
			else
				log::debug( "Module worker for {} (pid {}) {}", library, m_pid, description );
		}

		m_pid = -1;
	}

	failAll( reason, kind == Termination::FAILURE );
}

std::chrono::steady_clock::time_point WorkerProcess::lastActivity()
{
	const std::lock_guard< std::mutex > guard { m_calls_mutex };
	return m_last_activity;
}

std::vector< ipc::ManifestEntry > WorkerProcess::manifest()
{
	const std::lock_guard< std::mutex > guard { m_manifest_mutex };
	return m_manifest;
}

std::string WorkerProcess::signature()
{
	const std::lock_guard< std::mutex > guard { m_manifest_mutex };
	return m_signature;
}

bool WorkerProcess::manifestSeen()
{
	const std::lock_guard< std::mutex > guard { m_manifest_mutex };
	return m_manifest_seen;
}

std::expected< std::vector< ipc::ManifestEntry >, std::string > WorkerProcess::awaitManifestSync(
	const std::chrono::milliseconds timeout )
{
	std::unique_lock< std::mutex > guard { m_manifest_mutex };
	const auto ready { [ this ] { return m_manifest_seen || !m_alive.load(); } };
	m_manifest_ready.wait_for( guard, timeout, ready );

	if ( m_manifest_seen ) return m_manifest;
	if ( !m_alive.load() )
		return std::unexpected(
			std::format( "worker for {} died before announcing itself", m_settings.library.string() ) );

	return std::unexpected(
		std::format(
			"worker for {} did not announce itself within {}ms", m_settings.library.string(), timeout.count() ) );
}

void WorkerProcess::settleManifestWaiters()
{
	std::vector< std::function< void() > > waiters {};
	{
		const std::lock_guard< std::mutex > guard { m_manifest_mutex };
		waiters = std::move( m_manifest_waiters );
		m_manifest_waiters.clear();
	}

	for ( const auto& waiter : waiters ) waiter();
}

bool WorkerProcess::addManifestWaiter( std::function< void() > waiter )
{
	const std::lock_guard< std::mutex > guard { m_manifest_mutex };

	if ( m_manifest_seen || !m_alive.load() ) return false;

	m_manifest_waiters.emplace_back( std::move( waiter ) );
	return true;
}

IDHANTask< std::expected< std::vector< ipc::ManifestEntry >, std::string > > WorkerProcess::awaitManifest(
	const std::chrono::milliseconds timeout )
{
	using Manifest = std::expected< std::vector< ipc::ManifestEntry >, std::string >;

	struct Awaiter
	{
		std::shared_ptr< WorkerProcess > worker;
		std::chrono::milliseconds timeout;

		[[nodiscard]] bool await_ready() const noexcept { return worker->manifestSeen(); }

		void await_suspend( const std::coroutine_handle<> continuation ) const
		{
			// Publishing the continuation lets another thread destroy this awaiter.
			const auto owner { worker };
			const auto delay { timeout };
			// Both the notification and the timer fire; the flag decides which one owns the resume.
			auto resumed { std::make_shared< std::atomic_flag >() };

			auto resume = [ resumed, continuation ]
			{
				if ( resumed->test_and_set() ) return;
				resumeContinuation( continuation );
			};

			if ( !owner->addManifestWaiter( resume ) )
			{
				resume();
				return;
			}

			std::thread(
				[ timeout = delay, resume = std::move( resume ) ]() mutable
				{
					std::this_thread::sleep_for( timeout );
					resume();
				} )
				.detach();
		}

		[[nodiscard]] Manifest await_resume() const
		{
			if ( worker->manifestSeen() ) return worker->manifest();

			if ( !worker->alive() )
				return std::unexpected(
					std::format( "worker for {} died before announcing itself", worker->m_settings.library.string() ) );

			return std::unexpected(
				std::format(
					"worker for {} did not announce itself within {}ms",
					worker->m_settings.library.string(),
					timeout.count() ) );
		}
	};

	co_return co_await Awaiter { .worker = shared_from_this(), .timeout = timeout };
}

std::expected< void, std::string > WorkerProcess::post( const Json::Value& body, const std::span< const int > fds )
{
	if ( !m_alive.load() ) return std::unexpected( std::string { "worker is not running" } );

	{
		const std::lock_guard< std::mutex > guard { m_write_mutex };
		const auto queued { m_writer.enqueue( body, fds ) };
		if ( !queued ) return std::unexpected( queued.error() );
	}

	const std::uint64_t one { 1 };
	if ( ::write( m_wakeup.get(), &one, sizeof( one ) ) < 0 && errno != EAGAIN )
		return std::unexpected( std::format( "waking the worker IO thread failed: {}", std::strerror( errno ) ) );

	return {};
}

std::expected< void, std::string > WorkerProcess::appendGenerated(
	std::uint64_t call_id,
	std::uint64_t offset,
	ipc::UniqueFd fd )
{
	const auto output { inputForCall( call_id ).output };
	if ( !output ) return std::unexpected( "No active generator for this chunk" );
	return output->append( m_settings.generation_directory, m_settings.generation_limit, offset, std::move( fd ) );
}

bool WorkerProcess::rememberGenerated(
	std::uint64_t call_id,
	std::uint64_t ref,
	std::shared_ptr< const CallInput > input )
{
	const std::lock_guard guard { m_calls_mutex };
	if ( !m_calls.contains( call_id ) ) return false;
	return m_generated[ call_id ].try_emplace( ref, std::move( input ) ).second;
}

std::shared_ptr< const CallInput > WorkerProcess::generatedInput( std::uint64_t call_id, std::uint64_t ref )
{
	const std::lock_guard guard { m_calls_mutex };
	const auto call { m_generated.find( call_id ) };
	if ( call == m_generated.end() ) return {};
	const auto file { call->second.find( ref ) };
	return file == call->second.end() ? nullptr : file->second;
}

InFlightInput WorkerProcess::inputForCall( const std::uint64_t call_id )
{
	const std::lock_guard< std::mutex > guard { m_calls_mutex };

	const auto found { m_call_inputs.find( call_id ) };

	return found == m_call_inputs.end() ? InFlightInput {} : found->second;
}

IDHANTask< std::shared_ptr< CallOutcome > > WorkerProcess::call(
	Json::Value body,
	std::shared_ptr< const CallInput > input )
{
	const std::uint64_t call_id { m_next_call_id.fetch_add( 1 ) };
	body[ ipc::field::CALL_ID ] = Json::UInt64 { call_id };

	auto outcome { std::make_shared< CallOutcome >() };
	std::shared_ptr< GeneratedOutput > output {};
	if ( ipc::fromWire< ipc::CallOp >( body[ ipc::field::OP ] ) == ipc::CallOp::GENERATE )
	{
		output = std::make_shared< GeneratedOutput >();
		body[ ipc::field::GENERATION_LIMIT ] = Json::UInt64 { m_settings.generation_limit };
	}

	std::vector< int > fds {};

	if ( input != nullptr )
	{
		body[ ipc::field::FILE_SIZE ] = Json::UInt64 { input->size() };

		fds.emplace_back( input->fd() );

		const std::lock_guard< std::mutex > guard { m_calls_mutex };
		m_call_inputs.emplace(
			call_id,
			InFlightInput { .input = std::move( input ),
			                .mime_id = static_cast< MimeID >( body[ ipc::field::MIME_ID ].asInt() ),
			                .output = output } );
	}

	struct Suspender
	{
		WorkerProcess* worker;
		std::uint64_t call_id;
		std::shared_ptr< CallOutcome > outcome;
		Json::Value* body;
		const std::vector< int >* fds;

		[[nodiscard]] bool await_ready() const noexcept { return false; }

		bool await_suspend( std::coroutine_handle<> handle ) const
		{
			const auto owner { worker->shared_from_this() };
			const auto id { call_id };
			// Completion can destroy the awaiter as soon as the call is registered.
			const auto request { *body };
			const auto descriptors { *fds };
			{
				const std::lock_guard< std::mutex > guard { owner->m_calls_mutex };

				if ( !worker->m_alive.load() )
				{
					outcome->ok = false;
					outcome->error = "worker is not running";
					outcome->worker_died = true;
					return false;
				}

				worker->m_calls.emplace( call_id, PendingCall { .continuation = handle, .outcome = outcome } );

				worker->m_last_activity = std::chrono::steady_clock::now();
			}

			const auto posted { owner->post( request, descriptors ) };
			if ( !posted )
			{
				CallOutcome failure {};
				failure.ok = false;
				failure.error = posted.error();
				failure.worker_died = true;
				owner->finish( id, std::move( failure ) );
			}

			return true;
		}

		void await_resume() const noexcept {}
	};

	co_await Suspender { .worker = this, .call_id = call_id, .outcome = outcome, .body = &body, .fds = &fds };

	{
		const std::lock_guard< std::mutex > guard { m_calls_mutex };
		m_call_inputs.erase( call_id );
		m_generated.erase( call_id );
	}

	if ( output && outcome->ok )
	{
		if ( auto completed {
				 output->finish( outcome->blob, outcome->body[ ipc::field::FILE_SIZE ], m_settings.generation_limit ) };
		     !completed )
		{
			outcome->ok = false;
			outcome->error = completed.error();
		}
	}

	co_return outcome;
}

} // namespace idhan::modules
