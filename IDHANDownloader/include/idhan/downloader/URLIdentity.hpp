#pragma once

#include <string>

namespace idhan::downloader
{

struct URLIdentity
{
	std::string normalized;
	std::string canonical_url;
	std::string parser {};
	std::string url_class {};
	std::string origin {};
};

} // namespace idhan::downloader
