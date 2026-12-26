#pragma once

#include <optional>
#include <simdjson.h>
#include <string>
#include <vector>

#include "Pattern.hpp"
#include "idhan/downloader/URLIdentity.hpp"

struct MatchedURLPattern
{
	URLCaptures captures;
	const Pattern* pattern;
};

struct URLPattern
{
	explicit URLPattern( simdjson::dom::element json );
	std::optional< MatchedURLPattern > tryMatch( const ada::url_aggregator& url );

	std::string m_name;
	std::optional< std::string > m_generator {};
	idhan::downloader::URLType m_type { idhan::downloader::URLType::unknown };
	std::vector< Pattern > m_patterns;
	std::vector< std::string > m_remove_query;
	bool m_keep_query {};
};
