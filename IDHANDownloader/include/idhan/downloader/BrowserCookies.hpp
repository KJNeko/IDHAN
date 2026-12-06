#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace idhan::downloader
{

struct BrowserCookie
{
	std::string name;
	std::string value;
	std::string path;
	std::optional< std::int64_t > expires;
};

struct BrowserCookies
{
	std::string origin;
	std::vector< BrowserCookie > entries;
};

} // namespace idhan::downloader
