#pragma once

#include <ada.h>
#include <optional>
#include <string_view>

namespace idhan::downloader
{

[[nodiscard]] std::optional< ada::url_aggregator > tryParseHttpUrl( std::string_view url );

[[nodiscard]] ada::url_aggregator parseHttpUrl(
	std::string_view url,
	const ada::url_aggregator* base = nullptr,
	std::string_view field = "URL" );

} // namespace idhan::downloader
