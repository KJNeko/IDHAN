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
			SELECT
			    table_name
			FROM information_schema.tables
			WHERE table_name = $1
			    AND table_schema = $2
		)SQL",
		params ) };

	return table_result.size() > 0;
}

} // namespace idhan::db
