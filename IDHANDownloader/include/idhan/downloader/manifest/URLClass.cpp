#include "URLClass.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "JsonDecoding.hpp"
#include "idhan/downloader/URLHostname.hpp"
#include "idhan/downloader/url/Url.hpp"

using namespace idhan::downloader::manifest_json;

bool URLClass::matchesHost( const ada::url_aggregator& url ) const
{
	const auto hostname { idhan::downloader::normalizeHostname( url.get_hostname() ) };
	return std::ranges::any_of(
		m_hosts,
		[ hostname ]( const URLClassHost& host )
		{ return idhan::downloader::normalizeHostname( host.name ) == hostname; } );
}

std::optional< URLMatch > URLClass::tryMatch( const ada::url_aggregator& url )
{
	if ( !matchesHost( url ) ) return std::nullopt;

	return matchPatterns( url );
}

std::optional< URLMatch > URLClass::matchPatterns( const ada::url_aggregator& url )
{
	for ( auto& route : m_url_patterns )
	{
		auto match { route.tryMatch( url ) };
		if ( !match ) continue;

		const auto& pattern { *match->pattern };
		auto identified { identity(
			url,
			[ & ]( const std::string_view name )
			{
				if ( dropsQueryParameter( name ) ) return false;
				if ( std::ranges::contains( route.m_remove_query, name ) ) return false;
				if ( route.m_keep_query ) return true;

				return std::ranges::contains( pattern.m_search_pattern.m_queries, name, &SearchParameter::m_key )
			        || std::ranges::contains( pattern.m_optional_query, name );
			},
			m_compare_fragment ) };
		identified.parser = m_parser.value_or( "" );
		identified.type = route.m_type;

		return URLMatch {
			.url_class = m_id,
			.pattern = route.m_name,
			.generator = route.m_generator,
			.captures = std::move( match->captures ),
			.identity = std::move( identified )
		};
	}

	return std::nullopt;
}

bool URLClass::dropsQueryParameter( const std::string_view name ) const
{
	return std::ranges::contains( m_ephemeral_query, name ) || std::ranges::contains( m_remove_query, name );
}

idhan::downloader::URLIdentity URLClass::identity(
	const ada::url_aggregator& url,
	const std::function< bool( std::string_view ) >& keep,
	const bool keep_fragment ) const
{
	const auto normalized { idhan::downloader::normalizeQuery( url, m_sort_query ) };
	auto canonical { idhan::downloader::canonicalizeUrl( url, m_sort_query, keep, keep_fragment ) };

	const auto hostname { idhan::downloader::normalizeHostname( url.get_hostname() ) };
	for ( const auto& host : m_hosts )
	{
		if ( !host.m_points_to || idhan::downloader::normalizeHostname( host.name ) != hostname ) continue;

		if ( !canonical.set_hostname( *host.m_points_to ) )
			throw std::invalid_argument { "Invalid pointsTo hostname for " + host.name };
		break;
	}

	return { .normalized = std::string { normalized.get_href() },
	         .canonical_url = std::string { canonical.get_href() },
	         .url_class = m_id,
	         .origin = std::string { url.get_origin() } };
}

URLClass::URLClass( const element json ) :
  m_id { read< std::string >( json, "id" ) },
  m_version { read< std::uint64_t >( json, "version" ) },
  m_hosts { list< URLClassHost >( json, "hosts", true ) },
  m_request_rate { rate( json ) },
  m_user_agent { userAgent( json ) },
  m_parser { optional< std::string >( json, "parser" ) },
  m_url_patterns { list< URLPattern >( json, "url_patterns" ) },
  m_sort_query { optional< bool >( json, "sortQueryParameters" ).value_or( true ) },
  m_compare_fragment { optional< bool >( json, "compareFragment" ).value_or( true ) },
  m_remove_query { list< std::string >( json, "removeQuery" ) },
  m_ephemeral_query { list< std::string >( json, "ephemeralQuery" ) }
{
	for ( const auto& route : m_url_patterns )
	{
		for ( const auto& pattern : route.m_patterns )
		{
			for ( const auto& parameter : pattern.m_search_pattern.m_queries )
			{
				const bool removed { dropsQueryParameter( parameter.m_key )
					                 || std::ranges::contains( route.m_remove_query, parameter.m_key ) };
				if ( removed )
					throw std::invalid_argument { "URL class " + m_id + " removes required query parameter "
						                          + parameter.m_key + " from " + route.m_name };
			}
		}
	}

	spdlog::debug(
		"URL class {} v{}: {} hosts, {} URL rules; parser={}",
		m_id,
		m_version,
		m_hosts.size(),
		m_url_patterns.size(),
		m_parser.value_or( "none" ) );
}
