#pragma once
#include <string_view>

namespace pqxx
{
class transaction_base;
} // namespace pqxx

namespace idhan::db
{

[[nodiscard]] bool tableExists( pqxx::transaction_base& tx, std::string_view name, std::string_view schema );

} // namespace idhan::db
