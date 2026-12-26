#include "URLPattern.hpp"

#include "JsonDecoding.hpp"
#include <spdlog/spdlog.h>
#include <utility>

using namespace idhan::downloader::manifest_json;

static idhan::downloader::URLType patternType( const element json )
{
	const auto name { optional< std::string >( json, "type" ) };
	if ( !name ) return idhan::downloader::URLType::unknown;

	const auto type { idhan::downloader::parseURLType( *name ) };
	const bool declarable { type && type != idhan::downloader::URLType::unknown };
	if ( !declarable ) invalid( "type", "expected file, post, or gallery" );

	return *type;
}

URLPattern::URLPattern( const element json ) :
  m_name { read< std::string >( json, "name" ) },
  m_generator { optional< std::string >( json, "generator" ) },
  m_type { patternType( json ) },
  m_patterns { list< Pattern >( json, "patterns", true ) },
  m_remove_query { list< std::string >( json, "removeQuery" ) },
  m_keep_query { optional< bool >( json, "keepQuery" ).value_or( false ) }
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
