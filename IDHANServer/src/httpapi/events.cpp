#include "events.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "apiAuth.hpp"
#include "downloadSession.hpp"
#include "events/ServerEvents.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/streaming/SSEBodySource.hpp"
#include "jobs/JobContext.hpp"

namespace idhan::httpapi
{
static std::vector< std::string > splitTypes( const std::string_view text )
{
	std::vector< std::string > types {};
	std::size_t begin { 0 };
	while ( begin < text.size() )
	{
		const auto end { text.find( ',', begin ) };
		const auto length { end == std::string_view::npos ? text.size() - begin : end - begin };
		if ( length > 0 ) types.emplace_back( text.substr( begin, length ) );
		if ( end == std::string_view::npos ) break;
		begin = end + 1;
	}

	return types;
}

http::HTTPTask< http::EncodedResult< std::string, "text/event-stream" > > events(
	db::DBContext& db,
	http::Query< EventsQuery > query )
{
	auto streams {
		query.value.filter.has_value() ? splitTypes( query.value.filter.value() ) : std::vector< std::string > {}
	};
	for ( const auto& stream : streams )
	{
		if ( stream == "job" || stream == "item" || stream == "subscription" || stream == "downloader"
		     || stream == "download-list" )
			continue;

		co_return http::Response::error( 400, std::format( "Unknown event stream '{}'", stream ) );
	}

	// Subscribe before reading any baseline so changes made while it is read stay queued behind it.
	const bool include_jobs {
		streams.empty() || std::ranges::find( streams, std::string_view { "job" } ) != streams.end()
	};
	const bool include_download_lists {
		streams.empty() || std::ranges::find( streams, std::string_view { "download-list" } ) != streams.end()
	};
	auto subscription { server::events().subscribeEvents( std::move( streams ) ) };
	if ( include_jobs )
	{
		std::vector< http::SSEInitialEvent > jobs;
		jobs.push_back( getJobRuntime().eventSnapshot() );
		subscription.prependSnapshots( std::move( jobs ), subscription.checkpoint(), "job" );
	}

	if ( include_download_lists )
	{
		const auto checkpoint { subscription.checkpoint() };
		std::vector< http::SSEInitialEvent > lists;
		lists.push_back( co_await downloadListsEvent( db, true, {}, true, {} ) );
		subscription.prependSnapshots( std::move( lists ), checkpoint, "download-list" );
	}

	http::Response response {};
	response.body = proxygen::coro::HTTPSourceHolder { new http::SSEBodySource {
		std::move( response.message ), std::move( subscription ) } };
	co_return http::encodedResponse< std::string, "text/event-stream" >( std::move( response ) );
}

} // namespace idhan::httpapi
