#include "../include/management.hpp"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Weffc++"
#pragma GCC diagnostic ignored "-Wuseless-cast"
#pragma GCC diagnostic ignored "-Wswitch-enum"
#include <pqxx/nontransaction>
#include <pqxx/result>
#include <spdlog/spdlog.h>
#pragma GCC diagnostic pop

namespace idhan::db
{
bool tableExists( pqxx::transaction_base& tx, const std::string_view name, const std::string_view schema )
{
	pqxx::params params {};
	params.append( name );
	params.append( schema );
	const pqxx::result table_result { tx.exec(
		//language=postgresql
		R"SQL(
			SELECT 1
			FROM pg_catalog.pg_class c
			JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
			WHERE c.relname = $1 AND n.nspname = $2 AND c.relkind IN ('r', 'p')
		)SQL",
		params ) };

	return table_result.size() > 0;
}

} // namespace idhan::db
