#include "bandwidth.hpp"

#include <chrono>
#include <limits>

namespace idhan::httpapi
{

http::HTTPTask< http::JsonResult< std::vector< db::HostBandwidth > > > listBandwidth(
	db::DBContext& db,
	http::Query< BandwidthRequest > query )
{
	auto start { query.value.start.value_or( std::numeric_limits< std::int64_t >::min() ) };
	auto end { query.value.end.value_or( std::numeric_limits< std::int64_t >::max() ) };
	if ( query.value.seconds )
	{
		if ( query.value.start || query.value.end || *query.value.seconds <= 0 )
			co_return http::Response::error( 400, "Use positive seconds or explicit start/end bounds" );

		using namespace std::chrono;
		end = floor< seconds >( system_clock::now() ).time_since_epoch().count();
		start = end - *query.value.seconds;
	}

	if ( start >= end ) co_return http::Response::error( 400, "start must be before end (Unix seconds)" );

	co_return http::JsonResponse< std::vector< db::HostBandwidth > > { co_await db::bandwidthTotals( db, start, end ) };
}

} // namespace idhan::httpapi
