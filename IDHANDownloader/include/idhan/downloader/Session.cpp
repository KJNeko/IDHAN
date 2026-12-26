#include "Session.hpp"

#include <folly/ScopeGuard.h>
#include <folly/coro/AsyncScope.h>

#include <exception>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace idhan::downloader
{

struct ParserQueue
{
	std::deque< SessionEntry > entries;
	bool running {};
	std::optional< SessionUrlID > active_item {};
};

struct Session::Queues
{
	std::map< std::shared_ptr< const RegisteredParser >, ParserQueue > parsers;
	std::multiset< std::optional< SessionUrlID > > imports;
	std::size_t running {};
};

Session::Session( Downloader downloader, const UnmatchedURL unmatched, ProgressObserver stats ) :
  m_downloader( std::move( downloader ) ),
  m_unmatched( unmatched ),
  m_stats( std::move( stats ) )
{}

void Session::reportStats() const noexcept
{
	if ( !m_stats ) return;

	try
	{
		const auto describeEntries = []( const std::deque< SessionEntry >& entries )
		{
			Json::Value data;
			data[ "queued" ] = Json::UInt64 { entries.size() };
			data[ "item_ids" ] = Json::Value { Json::arrayValue };
			for ( const auto& entry : entries )
				if ( entry.item_id ) data[ "item_ids" ].append( *entry.item_id );
			return data;
		};
		std::size_t queued { m_incoming.size() };
		std::size_t active {};
		const auto describeQueue = [ & ]( const ParserQueue& queue )
		{
			queued += queue.entries.size();
			active += queue.active_item.has_value();
			auto data { describeEntries( queue.entries ) };
			if ( queue.active_item ) data[ "active_item_id" ] = *queue.active_item;
			return data;
		};

		Json::Value imports;
		imports[ "queued" ] = 0;
		imports[ "item_ids" ] = Json::Value { Json::arrayValue };
		imports[ "active_item_ids" ] = Json::Value { Json::arrayValue };

		Json::Value data;
		data[ "incoming" ] = describeEntries( m_incoming );
		data[ "parser_queues" ] = Json::Value { Json::arrayValue };
		if ( m_queues )
		{
			active += m_queues->imports.size();
			for ( const auto& item : m_queues->imports )
				if ( item ) imports[ "active_item_ids" ].append( *item );

			for ( const auto& [ parser, queue ] : m_queues->parsers )
			{
				auto stats { describeQueue( queue ) };
				if ( parser ) stats[ "parser" ] = parser->id;
				data[ "parser_queues" ].append( std::move( stats ) );
			}
		}
		data[ "import_queue" ] = std::move( imports );
		data[ "queued_items" ] = Json::UInt64 { queued };
		data[ "active_items" ] = Json::UInt64 { active };
		notifyProgress( m_stats, "downloader.stats", std::move( data ) );
	}
	catch ( ... )
	{}
}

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
	reportStats();
	m_ready.post();
}

folly::coro::Task<> Session::runEntry( SessionEntry entry, const bool has_parser )
{
	if ( !canStart( entry ) ) co_return;

	if ( !entry.started && entry.start )
	{
		auto started { co_await folly::coro::co_awaitTry( entry.start() ) };
		if ( started.hasException() )
		{
			co_await entry.complete( std::move( started ) );
			co_return;
		}

		if ( !started.value() ) co_return;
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
		pushOnExecutor( std::move( entry ) );
		co_return;
	}

	co_await entry.complete( std::move( result ) );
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
		queue.active_item = entry.item_id;
		reportStats();
		const auto clear_active { folly::makeGuard(
			[ & ]
			{
				queue.active_item.reset();
				reportStats();
			} ) };
		co_await runEntry( std::move( entry ), has_parser );
	}
}

folly::coro::Task<> Session::runImport( SessionEntry entry, Queues& queues )
{
	const auto active { queues.imports.insert( entry.item_id ) };
	reportStats();
	const auto finish { folly::makeGuard(
		[ & ]
		{
			queues.imports.erase( active );
			--queues.running;
			reportStats();
			m_ready.post();
		} ) };
	co_await runEntry( std::move( entry ), false );
}

folly::coro::Task<> Session::drain()
{
	co_await folly::coro::co_withExecutor( m_downloader.jsExecutor(), drainOnExecutor() );
}

folly::coro::Task<> Session::drainOnExecutor()
{
	if ( m_draining ) throw std::logic_error { "The session is already draining its queue" };

	Queues queues;
	m_draining = true;
	m_queues = &queues;
	const auto reset { folly::makeGuard(
		[ this ]
		{
			m_queues = nullptr;
			m_draining = false;
			reportStats();
		} ) };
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
				reportStats();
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

				if ( entry.url_import )
				{
					++queues.running;
					workers.add(
						folly::coro::co_withExecutor(
							m_downloader.jsExecutor(), runImport( std::move( entry ), queues ) ) );
					continue;
				}

				const auto parser { m_downloader.nextParser( *entry.routed ) };
				auto& queue { queues.parsers[ parser ] };
				queue.entries.push_back( std::move( entry ) );
				reportStats();
				if ( queue.running ) continue;

				queue.running = true;
				++queues.running;
				workers.add(
					folly::coro::co_withExecutor(
						m_downloader.jsExecutor(), runQueue( static_cast< bool >( parser ), queue, queues.running ) ) );
			}

			if ( queues.running == 0 ) break;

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
