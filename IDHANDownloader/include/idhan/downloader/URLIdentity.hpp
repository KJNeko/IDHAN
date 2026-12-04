#pragma once

#include <ada.h>
#include <functional>
#include <string>
#include <string_view>

namespace idhan::downloader
{

struct URLIdentity
{
	std::string normalized;
	std::string comparison_key;
	std::string parser {};
	std::string url_class {};
	std::string origin {};
};

[[nodiscard]] ada::url_aggregator normalizeQuery(
	ada::url_aggregator url,
	bool sort,
	const std::function< bool( std::string_view ) >& keep = {} );

} // namespace idhan::downloader
