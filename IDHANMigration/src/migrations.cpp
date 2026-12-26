#include "migrations.hpp"

#include <pqxx/pqxx>
#include <spdlog/spdlog.h>

#include <format>
#include <stdexcept>
#include <string>

#include "Migration.hpp"
#include "management.hpp"

namespace idhan::db
{
namespace
{
std::string version( const int major, const std::optional< int > minor )
{
	if ( minor ) return std::format( "{:04}.{:04}", major, *minor );
	return std::format( "{:04}", major );
}

void recordMigration( pqxx::work& tx, const Migration& migration )
{
	tx.exec(
		"INSERT INTO schema_migrations (major, minor, checksum) VALUES ($1, $2, $3)",
		pqxx::params { migration.major, migration.minor, migration.checksum } );
}

void adoptLegacySchema( pqxx::work& tx, const std::string_view schema )
{
	const auto legacy = tx.quote_name( schema ) + ".idhan_info";
	tx.exec( "LOCK TABLE " + legacy + " IN ACCESS EXCLUSIVE MODE" );
	const auto latest = tx.query_value< int >( "SELECT COALESCE(max(last_migration_id), 0) FROM " + legacy );
	if ( latest != 734 )
		throw std::runtime_error(
			std::format(
				"Found legacy migration {}. Automatic conversion requires migration 734. "
				"Use the pre-squash server to finish older migrations first.",
				latest ) );

	// The old runner committed the 734 marker after the final tag cleanup.
	if (
		!tx.query_value< bool >(
			"SELECT EXISTS (SELECT 1 FROM " + legacy
	        + " WHERE object_name = 'view_tag_sibling_groups' AND last_migration_id = 734 AND last_operation = 'drop')" )
	    || !tableExists( tx, "records", schema ) || !tableExists( tx, "tags", schema )
	    || tableExists( tx, "present_tag_mappings", schema ) )
		throw std::runtime_error(
			"Legacy schema does not match migration 734. Check the tag cleanup and migration history." );

	spdlog::info( "Adopting legacy migration 734 as 0001 in schema {}", schema );
	recordMigration( tx, migrations().front() );
	tx.exec( "ALTER TABLE " + legacy + " RENAME TO idhan_info_legacy" );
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
	const bool legacy = tableExists( tx, "idhan_info", schema );
	if ( legacy && tableExists( tx, "schema_migrations", schema ) )
		throw std::runtime_error(
			"Both idhan_info and schema_migrations exist. Resolve the conflicting histories before startup." );

	tx.exec( R"SQL(
		CREATE TABLE IF NOT EXISTS schema_migrations (
			major INTEGER NOT NULL,
			minor INTEGER,
			checksum TEXT NOT NULL,
			UNIQUE NULLS NOT DISTINCT (major, minor)
		)
	)SQL" );

	if ( legacy ) adoptLegacySchema( tx, schema );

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
		recordMigration( tx, migration );
	}
	tx.commit();
}
} // namespace idhan::db
