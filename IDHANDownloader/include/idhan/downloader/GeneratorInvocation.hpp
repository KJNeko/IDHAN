#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>

#include "manifest/Pattern.hpp"

namespace idhan::downloader
{

using GeneratorParameters = std::map< std::string, std::variant< std::string, std::int64_t > >;

struct GeneratorRequest
{
	std::string parser;
	std::string generator;
	GeneratorParameters params {};
	std::optional< std::string > site_id;
};

struct GeneratorInvocation
{
	std::string parser;
	std::string generator;
	std::string origin;
	URLCaptures params;
};

} // namespace idhan::downloader
