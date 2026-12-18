#pragma once

#include <pqxx/connection>

#include <string_view>

namespace idhan::db
{
void updateMigrations( pqxx::connection& connection, std::string_view schema );
} // namespace idhan::db
