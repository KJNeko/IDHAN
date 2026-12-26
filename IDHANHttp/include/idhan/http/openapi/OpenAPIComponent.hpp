#pragma once

#include <string>

namespace idhan::http
{

struct OpenAPIComponent
{
	std::string name {};
	std::string json {};
	std::string type_name {};
};

} // namespace idhan::http
