#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace idhan::downloader
{

void addSensitiveQueryParameters( std::span< const std::string > names );

//! Rewrites every HTTP(S) URL in the text without credentials, fragments, or registered sensitive query parameters.
//! Returns nothing when no URL in the text needed rewriting.
[[nodiscard]] std::optional< std::string > redactUrls( std::string_view text );

} // namespace idhan::downloader
