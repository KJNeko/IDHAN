#pragma once

#include <ada.h>
#include <optional>
#include <string>
#include <string_view>

namespace idhan::downloader
{

[[nodiscard]] std::string randomOAuthValue();
[[nodiscard]] std::string oauthCodeChallenge( std::string_view verifier );
[[nodiscard]] bool isVisibleAscii( std::string_view text );
[[nodiscard]] bool isOAuthHttpsUrl( const ada::url_aggregator& url );
[[nodiscard]] ada::url_aggregator oauthHttpsUrl( std::string_view text );

//! Empty state is for providers that supply their own state and do not echo the client's.
[[nodiscard]] std::optional< std::string > oauthCallbackCode(
	std::string_view callback,
	std::string_view redirect_uri,
	std::string_view state );

} // namespace idhan::downloader
