#include "ManagementConnection.hpp"

#include "ConnectionArguments.hpp"
#include "initialize.hpp"
#include "logging/log.hpp"
#include "migrations.hpp"

namespace idhan
{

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
