#pragma once

#include <stdexcept>

namespace idhan::downloader
{

class UnavailableError final : public std::runtime_error
{
  public:

	using std::runtime_error::runtime_error;
};

} // namespace idhan::downloader
