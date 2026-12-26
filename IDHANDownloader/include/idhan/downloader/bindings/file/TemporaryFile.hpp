#pragma once

#include <folly/File.h>
#include <folly/coro/Task.h>

#include <filesystem>
#include <string>

namespace idhan::js
{

[[nodiscard]] std::string randomFileName();
[[nodiscard]] folly::coro::Task< folly::File > createTemporaryFile( std::filesystem::path directory = {} );

} // namespace idhan::js
