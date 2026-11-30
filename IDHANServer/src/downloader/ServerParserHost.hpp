#pragma once

#include <memory>

namespace idhan::db
{
class DBContext;
}

namespace idhan::downloader
{

class ParserHost;

[[nodiscard]] std::shared_ptr< ParserHost > createServerParserHost( db::DBContext& db );

} // namespace idhan::downloader
