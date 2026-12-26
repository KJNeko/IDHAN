#pragma once

#include <optional>
#include <simdjson.h>
#include <string>

struct ParserOption
{
	explicit ParserOption( simdjson::dom::element json );

	std::string m_name;
	std::optional< bool > m_boolean_default;
};
