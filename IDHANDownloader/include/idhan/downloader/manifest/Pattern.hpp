#pragma once

#include <ada.h>
#include <optional>
#include <simdjson.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "JsonDecodingValues.hpp"

using AdaPattern = ada::url_pattern< ada::url_pattern_regex::std_regex_provider >;
using URLCaptures = std::unordered_map< std::string, std::string >;

struct SearchParameter
{
	SearchParameter( std::string name, const simdjson::dom::element json ) :
	  m_key { std::move( name ) },
	  m_value { idhan::downloader::manifest_json::decode< std::string >( json ) },
	  m_capture { m_value.starts_with( ':' ) }
	{
		if ( m_capture )
		{
			m_value.erase( 0, 1 );
		}
	}

	std::string m_key;
	std::string m_value;
	bool m_capture {};
};

struct SearchPattern
{
	[[nodiscard]] std::optional< URLCaptures > tryMatch( std::string_view search ) const;
	std::vector< SearchParameter > m_queries {};
};

struct Pattern
{
	std::optional< URLCaptures > tryMatch( const ada::url_aggregator& url );
	AdaPattern m_ada_pattern {};
	SearchPattern m_search_pattern {};
	std::vector< std::string > m_optional_query {};

  public:

	explicit Pattern( simdjson::dom::element json );
};
