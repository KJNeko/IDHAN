#include "migrations.hpp"

#include <pqxx/pqxx>
#include <spdlog/spdlog.h>

#include <format>
#include <stdexcept>
#include <string>

#include "Migration.hpp"

namespace idhan::db
{
namespace
{
std::string version( const int major, const std::optional< int > minor )
{
	if ( minor ) return std::format( "{:04}.{:04}", major, *minor );
	return std::format( "{:04}", major );
}
} // namespace

void updateMigrations( pqxx::connection& connection, const std::string_view schema )
{
	pqxx::work tx { connection };
	if ( tx.query_value< std::string >( "SELECT current_schema()" ) != schema )
		throw std::runtime_error( "Migration schema does not match the current search path" );

	tx.exec(
		"SELECT pg_advisory_xact_lock(hashtextextended($1, 0))",
		pqxx::params { "idhan-migrations:" + std::string { schema } } );
	tx.exec( R"SQL(
		CREATE TABLE IF NOT EXISTS schema_migrations (
			major INTEGER NOT NULL,
			minor INTEGER,
			checksum TEXT NOT NULL,
			UNIQUE NULLS NOT DISTINCT (major, minor)
		)
	)SQL" );

	const auto history =
		tx.exec( "SELECT major, minor, checksum FROM schema_migrations ORDER BY major, minor NULLS LAST" );
	const auto available = migrations();
	std::size_t applied {};
	for ( const auto& row : history )
	{
		const auto major = row[ 0 ].as< int >();
		const auto minor = row[ 1 ].as< std::optional< int > >();
		if ( applied >= available.size() || available[ applied ].major != major || available[ applied ].minor != minor
		     || available[ applied ].checksum != row[ 2 ].view() )
			throw std::runtime_error(
				"Migration history mismatch at " + version( major, minor )
			    + ". Restore the original migrations or migrate to a fresh database." );
		++applied;
	}

	for ( const auto& migration : available.subspan( applied ) )
	{
		spdlog::info( "Applying migration {}", version( migration.major, migration.minor ) );
		tx.exec( migration.sql );
		tx.exec(
			"INSERT INTO schema_migrations (major, minor, checksum) VALUES ($1, $2, $3)",
			pqxx::params { migration.major, migration.minor, migration.checksum } );
	}
	tx.commit();
}
} // namespace idhan::db
