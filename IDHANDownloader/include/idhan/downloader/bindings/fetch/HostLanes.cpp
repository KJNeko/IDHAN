#include "HostLanes.hpp"

#include <folly/String.h>

#include <chrono>
#include <utility>

#include "idhan/downloader/URLHostname.hpp"

namespace idhan::network
{

static const HostLanePolicy unlisted_host_policy {
	.rate = HostLaneRate { .requests = 1, .window = std::chrono::seconds { 2 } }
};

Json::Value describeHostLanePolicy( const HostLanePolicy& policy )
{
	Json::Value data;
	data[ "concurrency" ] = policy.concurrency;
	if ( const auto& rate { policy.rate } )
	{
		Json::Value limit;
		limit[ "requests" ] = rate->requests;
		limit[ "window_seconds" ] = Json::Int64 { rate->window.count() };
		limit[ "spread" ] = rate->spread;
		data[ "rate" ] = std::move( limit );
	}
	else
	{
		data[ "rate" ] = Json::Value {};
	}
	data[ "user_agent" ] = policy.user_agent ? Json::Value { *policy.user_agent } : Json::Value {};
	return data;
}

Json::Value HostLanes::rateLimits() const
{
	Json::Value data;
	data[ "default" ] = describeHostLanePolicy( unlisted_host_policy );
	Json::Value hosts { Json::objectValue };
	for ( const auto& [ host, entry ] : m_hosts )
	{
		auto policy { describeHostLanePolicy( entry.policy ) };
		policy[ "include_subdomains" ] = entry.include_subdomains;
		hosts[ host ] = std::move( policy );
	}
	data[ "hosts" ] = std::move( hosts );
	return data;
}

void HostLanes::add( std::string_view host, const bool share_subdomains, const HostLanePolicy policy )
{
	const bool wildcard { host.starts_with( "*." ) };
	if ( wildcard ) host.remove_prefix( 2 );

	std::string name { downloader::normalizeHostname( host ) };
	folly::toLowerAscii( name );
	m_hosts.try_emplace(
		std::move( name ), Entry { .include_subdomains = wildcard || share_subdomains, .policy = policy } );
}

void HostLanes::merge( HostLanes lanes )
{
	m_hosts.merge( lanes.m_hosts );
}

HostLanes::Assignment HostLanes::resolve( const std::string_view hostname ) const
{
	const auto requested { downloader::normalizeHostname( hostname ) };
	auto found { m_hosts.find( requested ) };
	for ( auto dot { requested.find( '.' ) }; dot != std::string_view::npos; dot = requested.find( '.', dot + 1 ) )
	{
		if ( found != m_hosts.end() ) break;

		const auto parent { m_hosts.find( requested.substr( dot + 1 ) ) };
		if ( parent == m_hosts.end() ) continue;

		if ( parent->second.include_subdomains ) found = parent;
	}

	if ( found == m_hosts.end() )
		return Assignment { .key = std::string { requested }, .policy = unlisted_host_policy };

	return Assignment { .key = std::string { requested }, .policy = found->second.policy };
}

} // namespace idhan::network
