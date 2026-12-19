#include "WorkerPool.hpp"

#include <format>
#include <vector>

#include "logging/log.hpp"

namespace idhan::modules
{

WorkerPool::WorkerPool(
	WorkerSettings settings,
	const ModuleResidency residency,
	const std::size_t rss_limit_kb,
	const std::chrono::seconds idle_timeout,
	WorkerProcess::CallbackHandler on_callback ) :
  m_settings( std::move( settings ) ),
  m_residency( residency ),
  m_on_callback( std::move( on_callback ) ),
  m_rss_limit_kb( rss_limit_kb ),
  m_idle_timeout( idle_timeout )
{}

std::expected< std::shared_ptr< WorkerProcess >, std::string > WorkerPool::acquire( const std::uint32_t depth )
{
	const std::lock_guard< std::mutex > guard { m_mutex };

	if ( m_shutting_down ) return std::unexpected( std::string { "module system is shutting down" } );

	if ( const auto it { m_workers.find( depth ) }; it != m_workers.end() && it->second->alive() ) return it->second;

	auto worker { std::make_shared< WorkerProcess >( m_settings, m_on_callback ) };

	if ( const auto started { worker->start() }; !started ) return std::unexpected( started.error() );

	if ( m_residency == ModuleResidency::PERSISTENT ) m_workers.insert_or_assign( depth, worker );

	return worker;
}

void WorkerPool::prewarm()
{
	if ( m_residency != ModuleResidency::PERSISTENT ) return;

	if ( const auto worker { acquire( 0 ) }; !worker )
		log::warn( "Could not pre-warm the worker for {}: {}", m_settings.library.string(), worker.error() );
}

IDHANTask< std::shared_ptr< CallOutcome > > WorkerPool::dispatch(
	Json::Value body,
	std::shared_ptr< const CallInput > input,
	const std::uint32_t depth )
{
	body[ ipc::field::DEPTH ] = static_cast< Json::UInt >( depth );

	for ( int attempt = 0; attempt < 2; ++attempt )
	{
		auto worker { acquire( depth ) };

		if ( !worker )
		{
			auto outcome { std::make_shared< CallOutcome >() };
			outcome->ok = false;
			outcome->error = worker.error();
			outcome->worker_died = true;
			co_return outcome;
		}

		auto manifest { co_await ( *worker )->awaitManifest( m_settings.liveness_grace ) };
		if ( !manifest )
		{
			( *worker )->terminate( "worker did not provide a valid startup manifest" );

			if ( attempt == 0 ) continue;

			auto outcome { std::make_shared< CallOutcome >() };
			outcome->ok = false;
			outcome->error = manifest.error();
			outcome->worker_died = true;
			co_return outcome;
		}

		auto outcome { co_await ( *worker )->call( body, input ) };

		if ( m_residency == ModuleResidency::SINGLE_RUN )
			( *worker )->terminate( "single-run worker finished its call", Termination::EXPECTED );

		if ( outcome->ok || !outcome->worker_died ) co_return outcome;

		if ( attempt == 0 )
		{
			log::warn(
				"Module worker for {} died during a call ({}); retrying once in a fresh process",
				m_settings.library.string(),
				outcome->error );

			{
				const std::lock_guard< std::mutex > guard { m_mutex };
				if ( const auto it { m_workers.find( depth ) }; it != m_workers.end() && it->second == *worker )
					m_workers.erase( it );
			}

			continue;
		}

		co_return outcome;
	}

	auto outcome { std::make_shared< CallOutcome >() };
	outcome->ok = false;
	outcome->error = std::format( "module worker for {} could not be kept alive", m_settings.library.string() );
	outcome->worker_died = true;
	co_return outcome;
}

void WorkerPool::maintain()
{
	std::vector< std::pair< std::shared_ptr< WorkerProcess >, std::string > > retiring {};

	{
		const std::lock_guard< std::mutex > guard { m_mutex };

		for ( auto it = m_workers.begin(); it != m_workers.end(); )
		{
			const auto& worker { it->second };
			// A dispatch holds a reference even before its first heartbeat reports an active call.
			if ( worker.use_count() > 1 || worker->activeCalls() > 0 )
			{
				++it;
				continue;
			}

			std::string reason {};
			if ( const auto rss { worker->rssKb() }; rss > m_rss_limit_kb )
				reason = std::format( "resident set {} KiB is over the {} KiB ceiling", rss, m_rss_limit_kb );
			else if ( std::chrono::steady_clock::now() - worker->lastActivity() > m_idle_timeout )
				reason = std::format( "idle for more than {}s", m_idle_timeout.count() );
			else
			{
				++it;
				continue;
			}

			retiring.emplace_back( worker, std::move( reason ) );
			it = m_workers.erase( it );
		}
	}

	for ( const auto& [ worker, reason ] : retiring )
	{
		log::info( "Retiring the module worker for {}: {}", m_settings.library.string(), reason );
		worker->terminate( reason, Termination::EXPECTED );
	}
}

void WorkerPool::shutdown()
{
	decltype( m_workers ) workers {};

	{
		const std::lock_guard< std::mutex > guard { m_mutex };
		m_shutting_down = true;
		workers.swap( m_workers );
	}

	for ( const auto& [ depth, worker ] : workers )
		worker->terminate( "server is shutting down", Termination::EXPECTED );
}

} // namespace idhan::modules
