#include "TagMaintenance.hpp"

#include <folly/coro/Task.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>

#include "idhan/db/DBContext.hpp"
#include "jobs/BackgroundJob.hpp"
#include "logging/log.hpp"

namespace idhan::maintenance
{
static runtime::Task< std::string > rebuildNextGraph( db::DBContext& db )
{
	auto transaction { co_await db.transaction() };
	// A complete PTR revision can take longer than an interactive query.
	co_await transaction.query( "SET LOCAL statement_timeout = '15min'" ).result();
	const auto rows { co_await transaction.query( "SELECT rebuild_next_tag_graph()" ).rows< std::string >() };
	co_await transaction.commit();
	co_return std::get< 0 >( rows.row( 0 ) );
}

std::jthread startTagMaintenance( db::DBContext& db, folly::Executor::KeepAlive<> executor )
{
	return std::jthread(
		[ &db, executor = std::move( executor ) ]( const std::stop_token stop )
		{
			jobs::BackgroundJob job { "Effective tag graphs", "tag_graphs" };
			std::mutex mutex;
			std::condition_variable_any wake;
			while ( !stop.stop_requested() )
			{
				try
				{
					const auto result {
						folly::coro::co_withExecutor( executor, rebuildNextGraph( db ) ).start().get()
					};
					if ( result == "rebuilt" )
					{
						job.processed();
						continue;
					}
					if ( result != "idle" )
					{
						job.recordFailure( result );
						log::warn( "Tag graph merge: {}", result );
					}
				}
				catch ( const std::exception& error )
				{
					job.recordFailure( error.what() );
					log::warn( "Tag graph maintenance failed: {}", error.what() );
				}
				std::unique_lock lock { mutex };
				wake.wait_for( lock, stop, std::chrono::seconds { 1 }, [] { return false; } );
			}
			job.finish();
		} );
}
} // namespace idhan::maintenance
