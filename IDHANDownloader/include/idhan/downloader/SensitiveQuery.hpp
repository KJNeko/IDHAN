#pragma once

#include <ada.h>
#include <span>
#include <string>

namespace idhan::downloader
{

void addSensitiveQueryParameters( std::span< const std::string > names );

std::string logSafeUrl( const ada::url_aggregator& url, bool mark_redactions = false );

} // namespace idhan::downloader
