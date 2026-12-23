#include "ManagementConnection.hpp"

#include <pqxx/version>

#include <chrono>
#include <cstdint>
#include <string_view>
#include <unordered_map>

#include "ConnectionArguments.hpp"
#include "idhan/formatBytes.hpp"
#include "initialize.hpp"
#include "logging/log.hpp"
#include "migrations.hpp"

namespace idhan
{
namespace
{
void logMaintenanceNotice( std::string_view message ) noexcept
{
	// libpqxx callbacks must never propagate exceptions.
	try
	{
		if ( message.ends_with( '\n' ) ) message.remove_suffix( 1 );
		if ( message.starts_with( "WARNING:" ) )
			log::warn( "PostgreSQL maintenance: {}", message );
		else
			log::info( "PostgreSQL maintenance: {}", message );
	}
	catch ( ... )
	{}
}

#if PQXX_VERSION_MAJOR < 8
class MaintenanceNotices final : public pqxx::errorhandler
{
  public:

	explicit MaintenanceNotices( pqxx::connection& connection ) : pqxx::errorhandler( connection ) {}

	bool operator()( const char* message ) noexcept override
	{
		logMaintenanceNotice( message );
		return false;
	}
};
#endif

std::string sizeChange( const std::uint64_t before, const std::uint64_t after )
{
	if ( before == after ) return "unchanged";
	if ( before > after ) return formatBytes( before - after ) + " smaller";
	return formatBytes( after - before ) + " larger";
}

void runMaintenance( pqxx::connection& connection )
{
	const auto started { std::chrono::steady_clock::now() };
	// VACUUM must run outside both the bootstrap and migration transactions.
	pqxx::nontransaction maintenance { connection };

	// Count each physical table once. Total relation size includes indexes and TOAST.
	const auto tableSizes = [ &maintenance ]
	{
		return maintenance.exec( R"SQL(
			SELECT c.oid, pg_catalog.format('%I.%I', n.nspname, c.relname) AS name,
			       pg_catalog.pg_total_relation_size(c.oid) AS bytes,
			       CASE WHEN c.reltuples < 0 THEN 'unknown' ELSE c.reltuples::bigint::text END AS estimated_rows
			FROM pg_catalog.pg_class c
			         JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
			WHERE c.relkind IN ('r', 'm') AND c.relpersistence <> 't'
			ORDER BY n.nspname, c.relname
		)SQL" );
	};

	std::unordered_map< std::uint32_t, std::uint64_t > sizes;
	for ( const auto& row : tableSizes() )
	{
		if ( !row[ 2 ].is_null() ) sizes.emplace( row[ 0 ].as< std::uint32_t >(), row[ 2 ].as< std::uint64_t >() );
	}

	{
#if PQXX_VERSION_MAJOR >= 8
		connection.set_notice_handler( logMaintenanceNotice );
#else
		MaintenanceNotices notices { connection };
#endif
		maintenance.exec( "VACUUM (VERBOSE, ANALYZE)" );
#if PQXX_VERSION_MAJOR >= 8
		connection.set_notice_handler( {} );
#endif
	}

	std::uint64_t total_before {};
	std::uint64_t total_after {};
	for ( const auto& row : tableSizes() )
	{
		const auto previous { sizes.find( row[ 0 ].as< std::uint32_t >() ) };
		if ( previous == sizes.end() || row[ 2 ].is_null() ) continue;

		const auto before { previous->second };
		const auto after { row[ 2 ].as< std::uint64_t >() };
		total_before += before;
		total_after += after;
		log::info(
			"Table {}: {} -> {} ({}), estimated rows: {}",
			row[ 1 ].view(),
			formatBytes( before ),
			formatBytes( after ),
			sizeChange( before, after ),
			row[ 3 ].view() );
	}

	const auto elapsed {
		std::chrono::duration_cast< std::chrono::seconds >( std::chrono::steady_clock::now() - started )
	};
	log::info(
		"Database maintenance finished in {}s. Total table size including indexes: {} -> {} ({})",
		elapsed.count(),
		formatBytes( total_before ),
		formatBytes( total_after ),
		sizeChange( total_before, total_after ) );
}
} // namespace

ManagementConnection::ManagementConnection( const ConnectionArguments& arguments ) : connection( arguments.format() )
{
	log::info( "Postgres management connection made" );

	const auto version { connection.server_version() };
	log::info( "PostgreSQL version: {}.{}", version / 10000, version % 10000 );
	if ( version < 180000 ) throw std::runtime_error( "IDHAN requires PostgreSQL 18 or newer" );

	{
		pqxx::work tx { connection };
		db::initializeDatabase( tx, arguments.schema, arguments.extension_schema );
		tx.commit();
	}

	if ( arguments.db_maintenance_before_launch )
	{
		log::info( "Running VACUUM and ANALYZE on database '{}'", arguments.dbname );
		runMaintenance( connection );
	}

	db::updateMigrations( connection, arguments.schema );

	log::info( "Database loading finished" );
}

void ManagementConnection::acquireDownloaderLock( const std::string& schema )
{
	pqxx::nontransaction transaction { connection };
	const auto result { transaction.exec(
		"SELECT pg_try_advisory_lock(hashtextextended($1, 0))", pqxx::params { "idhan-downloader:" + schema } ) };
	if ( !result[ 0 ][ 0 ].as< bool >() )
		throw std::runtime_error { "Another downloader already owns this database schema" };
}

std::string ConnectionArguments::format() const
{
	std::string str;
	if ( hostname.empty() ) throw std::runtime_error( "Hostname empty" );

	if ( port == std::numeric_limits< std::uint16_t >::quiet_NaN() ) throw std::runtime_error( "Port not set" );

	str += format_ns::format( "host={} ", hostname );
	str += format_ns::format( "port={} ", port );
	str += format_ns::format( "dbname={} ", dbname );
	str += format_ns::format( "user={} ", user );
	if ( !password.empty() ) str += format_ns::format( "password={} ", password );
	if ( log_level <= spdlog::level::debug ) str += "options='-c client_min_messages=debug1'";

	return str;
}

} // namespace idhan
