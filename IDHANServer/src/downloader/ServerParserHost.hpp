#pragma once

#include <memory>

namespace idhan::downloader
{

class ParserHost;

[[nodiscard]] std::shared_ptr< ParserHost > createServerParserHost();

} // namespace idhan::downloader
