#include "URLClass.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <utility>

#include "JsonDecoding.hpp"
#include "idhan/downloader/URLHostname.hpp"

using namespace idhan::downloader::manifest_json;

std::optional< URLMatch > URLClass::tryMatch( const ada::url_aggregator& url )
{
	const auto hostname { idhan::downloader::normalizeHostname( url.get_hostname() ) };
	bool host_matches {};
	for ( const auto& host : m_hosts )
	{
		if ( idhan::downloader::normalizeHostname( host.name ) == hostname )
		{
			host_matches = true;
			break;
		}
	}

	if ( !host_matches )
	{
		return std::nullopt;
	}

	return matchPatterns( url );
}

std::optional< URLMatch > URLClass::matchPatterns( const ada::url_aggregator& url )
{
	for ( auto& route : m_url_patterns )
	{
		auto match { route.tryMatch( url ) };
		if ( !match ) continue;

		const auto& declared { match->pattern->m_search_pattern.m_queries };
		auto comparison { idhan::downloader::normalizeQuery(
			url,
			m_sort_query,
			[ & ]( const std::string_view name )
			{
				if ( std::ranges::contains( m_ephemeral_query, name ) ) return false;

				if ( std::ranges::contains( m_remove_query, name ) ) return false;

				if ( std::ranges::contains( route.m_remove_query, name ) ) return false;

				return std::ranges::contains( declared, name, &SearchParameter::m_key );
			} ) };
		if ( !m_compare_fragment ) comparison.set_hash( "" );

		return URLMatch {
			m_id,
			route.m_name,
			route.m_generator,
			std::move( match->captures ),
			{ std::string { url.get_href() },
			  std::string { comparison.get_href() },
			  m_parser.value_or( "" ),
			  m_id,
			  std::string { url.get_origin() } }
		};
	}

	return std::nullopt;
}

URLClass::URLClass( element json ) :
  m_id { read< std::string >( json, "id" ) },
  m_version { read< std::uint64_t >( json, "version" ) },
  m_hosts { list< URLClassHost >( json, "hosts", true ) },
  m_request_rate { rate( json ) },
  m_parser { optional< std::string >( json, "parser" ) },
  m_url_patterns { list< URLPattern >( json, "url_patterns" ) },
  m_generators { list< URLGenerator >( json, "generators" ) },
  m_sort_query { optional< bool >( json, "sortQueryParameters" ).value_or( true ) },
  m_compare_fragment { optional< bool >( json, "compareFragment" ).value_or( true ) },
  m_remove_query { list< std::string >( json, "removeQuery" ) },
  m_ephemeral_query { list< std::string >( json, "ephemeralQuery" ) }
{
	spdlog::debug(
		"URL class {} v{}: {} hosts, {} URL rules, {} generators; parser={}",
		m_id,
		m_version,
		m_hosts.size(),
		m_url_patterns.size(),
		m_generators.size(),
		m_parser.value_or( "none" ) );
}
