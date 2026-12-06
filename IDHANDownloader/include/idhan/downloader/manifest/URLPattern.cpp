#include "URLPattern.hpp"

#include "JsonDecoding.hpp"
#include <spdlog/spdlog.h>
#include <utility>

using namespace idhan::downloader::manifest_json;

URLPattern::URLPattern( const element json ) :
  m_name { read< std::string >( json, "name" ) },
  m_generator { optional< std::string >( json, "generator" ) },
  m_patterns { list< Pattern >( json, "patterns", true ) },
  m_remove_query { list< std::string >( json, "removeQuery" ) }
{}

std::optional< MatchedURLPattern > URLPattern::tryMatch( const ada::url_aggregator& url )
{
	for ( auto& pattern : m_patterns )
	{
		auto captures { pattern.tryMatch( url ) };
		if ( captures.has_value() )
		{
			return MatchedURLPattern { std::move( *captures ), &pattern };
		}
	}

	return std::nullopt;
}
