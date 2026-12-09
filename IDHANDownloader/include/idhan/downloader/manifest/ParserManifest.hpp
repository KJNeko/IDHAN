#pragma once

#include <cstdint>
#include <simdjson.h>
#include <string>
#include <string_view>
#include <vector>

#include "ParserCookie.hpp"
#include "ParserDiscovery.hpp"
#include "ParserHandler.hpp"
#include "ParserOption.hpp"
#include "ParserOAuth.hpp"

struct ParserManifest
{
	explicit ParserManifest( simdjson::dom::element json );

	[[nodiscard]] const ParserHandler* findHandler( std::string_view id ) const;
	[[nodiscard]] const ParserHandler& generatorHandler( std::string_view id ) const;

	std::uint32_t m_format_version {};
	std::string m_sdk_version;
	std::string m_id;
	std::uint64_t m_version {};
	std::vector< ParserOption > m_options {};
	std::vector< ParserHandler > m_handlers {};
	std::vector< ParserDiscovery > m_discoveries {};
	std::vector< ParserCookie > m_cookies {};
	std::vector< std::string > m_sensitive_query {};
	std::optional< ParserOAuth > m_oauth {};
};
