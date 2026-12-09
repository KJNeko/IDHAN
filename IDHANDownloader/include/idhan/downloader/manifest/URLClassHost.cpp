#include "URLClassHost.hpp"

#include "JsonDecoding.hpp"
#include <spdlog/spdlog.h>

using namespace idhan::downloader::manifest_json;

URLClassRetry::URLClassRetry( element json ) :
  m_code { read< std::uint16_t >( json, "code" ) },
  m_count { read< std::uint32_t >( json, "count" ) },
  m_wait { optional< double >( json, "wait" ) }
{
	if ( m_code < 100 || m_code > 599 ) invalid( "code", "invalid HTTP status" );

	if ( m_wait && m_wait.value() < 0 ) invalid( "wait", "must be nonnegative" );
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
}
