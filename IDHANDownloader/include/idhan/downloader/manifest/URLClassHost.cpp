#include "URLClassHost.hpp"

#include <ada.h>
#include <chrono>

#include "JsonDecoding.hpp"

using namespace idhan::downloader::manifest_json;

URLClassRetry::URLClassRetry( element json ) :
  m_code { read< std::uint16_t >( json, "code" ) },
  m_count { read< std::uint32_t >( json, "count" ) },
  m_wait { optional< double >( json, "wait" ) }
{
	if ( m_code < 100 || m_code > 599 ) invalid( "code", "invalid HTTP status" );

	constexpr std::chrono::seconds longest_wait { std::chrono::years { 1 } };
	if ( m_wait && ( *m_wait < 0 || *m_wait > longest_wait.count() ) )
		invalid( "wait", "must be between zero and one year in seconds" );
}

URLClassHost::URLClassHost( element json )
{
	if ( json.is_string() )
	{
		name = decode< std::string >( json );
		return;
	}

	name = read< std::string >( json, "host" );
	m_request_rate = rate( json );
	m_user_agent = userAgent( json );
	m_retry = list< URLClassRetry >( json, "retry" );
	m_points_to = optional< std::string >( json, "pointsTo" );
	if ( m_points_to )
	{
		const auto target { ada::parse< ada::url_aggregator >( "https://" + *m_points_to ) };
		if ( name.contains( '*' ) || m_points_to->contains( '*' ) || !target || target->get_hostname() != *m_points_to )
			invalid( "pointsTo", "expected an exact, normalized hostname" );
	}
}
