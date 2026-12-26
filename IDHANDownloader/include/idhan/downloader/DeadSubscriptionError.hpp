#pragma once

#include <stdexcept>

namespace idhan::downloader
{

class DeadSubscriptionError final : public std::runtime_error
{
  public:

	using std::runtime_error::runtime_error;
};

} // namespace idhan::downloader
