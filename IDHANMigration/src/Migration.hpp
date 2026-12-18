#pragma once

#include <optional>
#include <span>
#include <string_view>

namespace idhan::db
{
struct Migration
{
	int major;
	std::optional< int > minor;
	std::string_view sql;
	std::string_view checksum;
};

std::span< const Migration > migrations();
} // namespace idhan::db
