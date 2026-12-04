#pragma once

#include <proxygen/lib/http/HTTPMethod.h>

#include <simdjson.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "idhan/http/request/RequestParameters.hpp"

namespace idhan::http
{

struct JsonParameterObject
{
	//! Empty selects the root object. A "*" segment traverses array elements;
	//! undeclared object paths (including free-form maps) are not inspected.
	std::vector< std::string > path;
	std::vector< std::string > names;
};

struct ParameterRules
{
	std::vector< std::string > query {};
	std::vector< JsonParameterObject > json {};
};

[[nodiscard]] std::vector< std::string > unknownQueryParameters(
	const RequestParameters& parameters,
	std::span< const std::string > allowed );

[[nodiscard]] std::vector< std::string > unknownJsonParameters(
	simdjson::dom::element document,
	std::span< const JsonParameterObject > declarations );

void warnUnknownParameters(
	std::span< const std::string > names,
	std::string_view location,
	proxygen::HTTPMethod method,
	std::string_view path );

} // namespace idhan::http
