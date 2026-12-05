#include "Session.hpp"

#include <folly/ScopeGuard.h>
#include <folly/coro/AsyncScope.h>

#include <exception>
#include <map>
#include <stdexcept>
#include <utility>

namespace idhan::downloader
{

struct ParserQueue
{
	std::deque< SessionEntry > entries;
	bool running {};
};

Session::Session( Downloader downloader, const UnmatchedURL unmatched ) :
  m_downloader( std::move( downloader ) ),
  m_unmatched( unmatched )
{}

folly::coro::Task<> Session::enqueue(
	std::string url,
	std::shared_ptr< ParserHost > host,
	Completion complete,
	const Source source )
{
	return enqueue( { std::move( url ), std::move( host ), std::move( complete ), source } );
}

folly::coro::Task<> Session::enqueue(
	GeneratorInvocation generator,
	std::shared_ptr< ParserHost > host,
	Completion complete,
	const Source source )
{
	return enqueue(
		{ .url = {},
		  .host = std::move( host ),
		  .complete = std::move( complete ),
		  .source = source,
		  .generator = std::move( generator ) } );
}

folly::coro::Task<> Session::enqueue( SessionEntry entry )
{
	co_await folly::coro::co_withExecutor( m_downloader.jsExecutor(), enqueueOnExecutor( std::move( entry ) ) );
}

void Session::stopStartingRoots() noexcept
{
	m_start_roots = false;
	m_import_cancellation.requestCancellation();
}

bool Session::canStart( const SessionEntry& entry ) const noexcept
{
	return entry.started || entry.source == Source::follow || m_start_roots.load();
}

folly::coro::Task<> Session::enqueueOnExecutor( SessionEntry entry )
{
	pushOnExecutor( std::move( entry ) );
	co_return;
}

void Session::pushOnExecutor( SessionEntry entry )
{
	if ( !entry.host ) throw std::invalid_argument { "A queued URL requires a parser host" };

	if ( !entry.complete ) throw std::invalid_argument { "A queued URL requires a completion callback" };

	m_incoming.push_back( std::move( entry ) );
	m_ready.post();
}

folly::coro::Task<> Session::runQueue( const bool has_parser, ParserQueue& queue, std::size_t& running )
{
	const auto finish { folly::makeGuard(
		[ & ]
		{
			queue.running = false;
			--running;
			m_ready.post();
		} ) };
	while ( !queue.entries.empty() )
	{
		auto entry { std::move( queue.entries.front() ) };
		queue.entries.pop_front();
		if ( !canStart( entry ) ) continue;

		if ( !entry.started && entry.start )
		{
			auto started { co_await folly::coro::co_awaitTry( entry.start() ) };
			if ( started.hasException() )
			{
				co_await entry.complete( std::move( started ) );
				continue;
			}

			if ( !started.value() ) continue;
		}

		entry.started = true;
		auto task {
			entry.url_import ?
				m_downloader.runImport( entry.host, std::move( *entry.url_import ), m_import_cancellation.getToken() ) :
				m_downloader.runNext( *entry.routed, entry.host, m_unmatched )
		};
		auto result { co_await folly::coro::co_awaitTry( std::move( task ) ) };
		const bool can_try_next_parser { has_parser && entry.routed->unclaimed() };
		if ( can_try_next_parser && result.hasValue() && !result.value() )
		{
			m_incoming.push_back( std::move( entry ) );
			m_ready.post();
			continue;
		}

		co_await entry.complete( std::move( result ) );
	}
}

folly::coro::Task<> Session::drain()
{
	co_await folly::coro::co_withExecutor( m_downloader.jsExecutor(), drainOnExecutor() );
}

folly::coro::Task<> Session::drainOnExecutor()
{
	if ( m_draining ) throw std::logic_error { "The session is already draining its queue" };

	m_draining = true;
	const auto reset { folly::makeGuard( [ this ] { m_draining = false; } ) };
	std::map< std::shared_ptr< const RegisteredParser >, ParserQueue > queues;
	ParserQueue import_queue;
	std::size_t running {};
	folly::coro::AsyncScope workers { true };
	std::exception_ptr routing_error;
	try
	{
		while ( true )
		{
			while ( !m_incoming.empty() )
			{
				auto entry { std::move( m_incoming.front() ) };
				m_incoming.pop_front();
				if ( !canStart( entry ) ) continue;

				if ( !entry.url_import && !entry.routed )
				{
					auto routed { folly::makeTryWith(
						[ & ]
						{
							if ( entry.generator ) return m_downloader.route( std::move( *entry.generator ) );

							return m_downloader.route( entry.url );
						} ) };
					if ( routed.hasException() )
					{
						co_await entry.complete( folly::Try< bool > { std::move( routed.exception() ) } );
						continue;
					}

					entry.routed = std::move( routed.value() );
				}

				const auto parser { entry.url_import ? nullptr : m_downloader.nextParser( *entry.routed ) };
				auto& queue { entry.url_import ? import_queue : queues[ parser ] };
				queue.entries.push_back( std::move( entry ) );
				if ( queue.running ) continue;

				queue.running = true;
				++running;
				workers.add(
					folly::coro::co_withExecutor(
						m_downloader.jsExecutor(), runQueue( static_cast< bool >( parser ), queue, running ) ) );
			}

			if ( running == 0 ) break;

			m_ready.reset();
			co_await m_ready;
		}
	}
	catch ( ... )
	{
		routing_error = std::current_exception();
	}

	co_await workers.joinAsync();
	if ( routing_error ) std::rethrow_exception( routing_error );
}

} // namespace idhan::downloader
