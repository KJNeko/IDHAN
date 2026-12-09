#pragma once

#include <stdexcept>

namespace idhan::downloader
{

class OAuthAuthorizationRequired final : public std::runtime_error
{
  public:

	OAuthAuthorizationRequired() : std::runtime_error { "OAuth authorization required" } {}
};

} // namespace idhan::downloader
