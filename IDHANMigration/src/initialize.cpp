#include "initialize.hpp"

#include <pqxx/pqxx>

#include <stdexcept>
#include <string>

#include "idhan/db/SearchPath.hpp"
#include "management.hpp"

namespace idhan::db
{
void ensureDatabaseExtensions(
	pqxx::dbtransaction& tx,
	const std::string_view schema,
	const std::string_view extension_schema )
{
	const auto extensions { tx.exec(
		//language=postgresql
		R"SQL(
			SELECT
			    required.name,
			    n.nspname
			FROM (
			    VALUES ('pgcrypto'),
			        ('pg_trgm'),
			        ('pg_stat_statements'),
			        ('vector'),
			        ('age')
			) AS required (name)
			    LEFT JOIN pg_catalog.pg_extension e ON e.extname = required.name
			    LEFT JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace
		)SQL" ) };
	std::string problems {};
	for ( const auto& extension : extensions )
	{
		const auto name { extension[ 0 ].as< std::string >() };
		const auto target_schema { name == "age" ? AGE_SCHEMA : extension_schema };
		const bool allow_legacy_schema { name != "vector" && name != "age" };
		if ( extension[ 1 ].is_null() )
		{
			// AGE creates its fixed schema during installation on a fresh database.
			auto statement { "CREATE EXTENSION IF NOT EXISTS " + tx.quote_name( name ) };
			if ( name != "age" ) statement += " WITH SCHEMA " + tx.quote_name( target_schema );

			try
			{
				pqxx::subtransaction install { tx };
				install.exec( statement );
				const auto installed_schema { install.query_value< std::string >(
					//language=postgresql
					R"SQL(
						SELECT
						    n.nspname
						FROM pg_catalog.pg_extension e
						    JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace
						WHERE e.extname = $1
					)SQL",
					pqxx::params { name } ) };
				if ( installed_schema != target_schema )
					throw std::runtime_error(
						"Extension " + name + " must be installed in " + install.quote_name( target_schema ) );

				install.commit();
			}
			catch ( const pqxx::sql_error& error )
			{
				problems += "\nCould not install " + name + " in " + tx.quote_name( target_schema ) + " (SQLSTATE "
				          + std::string { error.sqlstate() } + "): " + error.what()
				          + "\nAsk the database administrator to run: " + statement + ";";
			}
			continue;
		}

		const auto installed_schema { extension[ 1 ].as< std::string >() };
		if ( installed_schema == target_schema ) continue;

		// Existing installations may keep older extension migrations in their application schema.
		if ( allow_legacy_schema && installed_schema == schema ) continue;

		problems += "\nExtension " + name + " is installed in " + tx.quote_name( installed_schema )
		          + "; it must be available in " + tx.quote_name( target_schema );
		if ( allow_legacy_schema ) problems += " or the configured application schema";
		problems += ".";
	}

	if ( !problems.empty() )
		throw std::runtime_error(
			"Required PostgreSQL extensions could not be installed or are outside IDHAN's search path. "
			"Ask the database administrator to install or configure them before startup. "
			"IDHAN does not relocate or update existing extensions."
		    + problems );
}

void initializeDatabase(
	pqxx::dbtransaction& tx,
	const std::string_view schema,
	const std::string_view extension_schema )
{
	const auto search_path { makeSearchPath( schema, extension_schema ) };
	if ( schema != "public" && tableExists( tx, "idhan_info", "public" ) )
		throw std::runtime_error(
			"Found public.idhan_info outside the configured application schema. "
			"Select the legacy schema before starting IDHAN." );

	pqxx::subtransaction bootstrap { tx };
	if ( !bootstrap.query_value< bool >(
			 //language=postgresql
			 R"SQL(
				 SELECT
				     EXISTS (
				         SELECT
				             1
				         FROM pg_catalog.pg_namespace
				         WHERE nspname = $1
				     )
			 )SQL",
			 pqxx::params { extension_schema } ) )
		bootstrap.exec(
			//language=postgresql
			R"SQL(
				CREATE SCHEMA
			)SQL"
		    + bootstrap.quote_name( extension_schema ) );

	// CREATE EXTENSION can load AGE in this session even when new pool connections would lack its hooks.
	if ( !bootstrap.query_value< bool >(
			 //language=postgresql
			 R"SQL(
			SELECT EXISTS (
			    SELECT 1 FROM pg_catalog.pg_get_loaded_modules()
			    WHERE file_name = 'age.so' OR file_name LIKE '%/age.so'
			)
		)SQL" ) )
		throw std::runtime_error(
			"Apache AGE is not loaded. Install AGE and add age to session_preload_libraries for IDHAN connections." );

	ensureDatabaseExtensions( bootstrap, schema, extension_schema );

	bootstrap.exec(
		//language=postgresql
		R"SQL(
			CREATE SCHEMA IF NOT EXISTS
		)SQL"
	    + bootstrap.quote_name( schema ) );
	bootstrap.exec(
		//language=postgresql
		R"SQL(
			SELECT
			    pg_catalog.set_config('search_path', $1, false)
		)SQL",
		pqxx::params { search_path } );
	bootstrap.commit();
}
} // namespace idhan::db
