#pragma once

#include <optional>
#include <simdjson.h>
#include <string>
#include <string_view>
#include <vector>

#include "ParserCookie.hpp"
#include "ParserDiscovery.hpp"
#include "ParserHandler.hpp"
#include "ParserOAuth.hpp"

struct ParserManifest
{
	explicit ParserManifest( simdjson::dom::element json );

	[[nodiscard]] const ParserHandler* findHandler( std::string_view id ) const;
	[[nodiscard]] const ParserHandler& generatorHandler( std::string_view id ) const;

	std::string m_id;
	std::vector< ParserHandler > m_handlers {};
	std::vector< ParserDiscovery > m_discoveries {};
	std::vector< ParserCookie > m_cookies {};
	std::vector< std::string > m_sensitive_query {};
	std::optional< ParserOAuth > m_oauth {};
};
