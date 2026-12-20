#include "records.hpp"

#include <format>
#include <utility>
#include <vector>

#include "LookupCaches.hpp"
#include "caching/recordCaches.hpp"
#include "idhan/SHA256.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/db/DBError.hpp"
#include "idhan/db/DBTransaction.hpp"

namespace idhan::db
{

static runtime::Task< std::optional< RecordID > > findRecordWith( const SHA256& sha256, DBContext& db )
{
	db::DBBindings bindings {};
	bindings.bind( std::vector< std::byte > { sha256.data().begin(), sha256.data().end() } );

	const auto rows{
		co_await db
				 .query(
					 //language=postgresql
					 R"SQL(
					SELECT
					    record_id
					FROM records
					WHERE sha256 = $1
				)SQL",
					 std::move( bindings ) )
			.rows< RecordID >()
	};

	if ( rows.empty() ) co_return std::nullopt;
	co_return std::get< 0 >( rows.row( 0 ) );
}

template < typename Database >
static runtime::Task< std::expected< RecordID, std::string > > createRecordWith( const SHA256& sha256, Database& db )
{
	db::DBBindings bindings {};
	bindings.bind( std::vector< std::byte > { sha256.data().begin(), sha256.data().end() } );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					-- Only allocate a serial ID on a miss. Return the winning ID if concurrent inserts race.
					WITH existing AS (
					    SELECT record_id FROM records WHERE sha256 = $1
					), saved AS (
					    INSERT INTO records (sha256)
					    SELECT $1 WHERE NOT EXISTS (SELECT 1 FROM existing)
					    ON CONFLICT (sha256) DO UPDATE SET record_id = records.record_id
					    RETURNING record_id
					)
					SELECT record_id FROM existing
					UNION ALL
					SELECT record_id FROM saved
				)SQL",
				std::move( bindings ) )
			.template rows< RecordID >()
	};

	if ( rows.empty() ) co_return std::unexpected( std::format( "Failed to insert record {}", sha256.hex() ) );

	co_return std::get< 0 >( rows.row( 0 ) );
}

static auto& recordIds()
{
	static cache::Cache< SHA256, RecordID > ids { cache::budget( "record_ids_kb", 131072 ) };
	return ids;
}

caching::CacheStats cache::recordIdStats()
{
	return recordIds().stats();
}

runtime::Task< std::optional< std::vector< RecordID > > > recordsForHashes(
	const std::vector< SHA256 >& hashes,
	DBContext& db )
{
	std::vector< RecordID > ids( hashes.size() );
	std::vector< std::size_t > missing;
	std::vector< std::vector< std::byte > > raw;
	for ( std::size_t i = 0; i < hashes.size(); ++i )
	{
		if ( const auto id { recordIds().lookup( hashes[ i ] ) } )
		{
			ids[ i ] = *id;
			continue;
		}

		missing.push_back( i );
		const auto& bytes { hashes[ i ].data() };
		raw.emplace_back( bytes.begin(), bytes.end() );
	}

	if ( missing.empty() )
	{
		caching::recordExistsCache().insertAll( ids );
		co_return ids;
	}

	DBBindings bindings;
	bindings.bind( raw );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT records.record_id, input.ord
					FROM unnest($1::bytea[]) WITH ORDINALITY AS input(sha256, ord)
					JOIN records USING (sha256)
				)SQL",
				std::move( bindings ) )
			.rows< RecordID, std::int64_t >()
	};

	if ( rows.size() != missing.size() ) co_return std::nullopt;
	for ( const auto& [ id, ord ] : rows )
	{
		const auto index { missing[ static_cast< std::size_t >( ord ) - 1 ] };
		ids[ index ] = id;
		recordIds().insert( hashes[ index ], id );
		cache::recordHashes().insert( id, hashes[ index ] );
	}
	caching::recordExistsCache().insertAll( ids );
	co_return ids;
}

runtime::Task< std::optional< RecordID > > recordForHash( const SHA256& sha256, db::DBContext& db )
{
	auto id { recordIds().lookup( sha256 ) };
	if ( !id )
	{
		id = co_await findRecordWith( sha256, db );
		if ( id )
		{
			recordIds().insert( sha256, *id );
			cache::recordHashes().insert( *id, sha256 );
		}
	}

	if ( id ) caching::recordExistsCache().insert( *id );
	co_return id;
}

runtime::Task< std::expected< RecordID, std::string > > ensureRecord( const SHA256& sha256, db::DBContext& db )
{
	if ( const auto id { recordIds().lookup( sha256 ) } )
	{
		caching::recordExistsCache().insert( *id );
		co_return *id;
	}

	auto result { co_await createRecordWith( sha256, db ) };
	if ( result )
	{
		recordIds().insert( sha256, *result );
		cache::recordHashes().insert( *result, sha256 );
		caching::recordExistsCache().insert( *result );
	}
	co_return result;
}

runtime::Task< std::expected< RecordID, std::string > > ensureRecord(
	const SHA256& sha256,
	db::DBTransaction& transaction )
{
	// Keep transaction-local results private until a committed lookup sees them.
	co_return co_await createRecordWith( sha256, transaction );
}

// Only retry standalone mapping statements. A deadlock aborts the entire
// transaction, so retrying a statement inside a caller's transaction is unsafe.
runtime::Task<> writeTagMappings( DBContext& db, std::string sql, DBBindings bindings )
{
	constexpr int max_attempts = 3;
	for ( int attempt = 1;; ++attempt )
	{
		try
		{
			co_await db.query( sql, bindings ).result();
			co_return;
		}
		catch ( const DBQueryError& error )
		{
			if ( error.diagnostics().sqlstate != "40P01" || attempt == max_attempts ) throw;
		}
	}
}

runtime::Task<> addRecordTagMappings(
	DBContext& db,
	const RecordID record_id,
	const std::vector< TagID >& tag_ids,
	const TagDomainID tag_domain_id )
{
	if ( tag_ids.empty() ) co_return;

	DBBindings bindings;
	bindings.bind( record_id );
	bindings.bind( tag_ids );
	bindings.bind( tag_domain_id );
	co_await writeTagMappings(
		db,
		//language=postgresql
		R"SQL(
			INSERT INTO tag_mappings (record_id, tag_id, tag_domain_id)
			SELECT $1, tag_id, $3
			FROM UNNEST($2) AS tags(tag_id)
			ON CONFLICT DO NOTHING
		)SQL",
		std::move( bindings ) );
}

} // namespace idhan::db
