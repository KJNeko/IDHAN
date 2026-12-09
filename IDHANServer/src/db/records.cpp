#include "records.hpp"

#include <format>
#include <utility>
#include <vector>

#include "idhan/SHA256.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/db/DBTransaction.hpp"

namespace idhan::db
{

template < typename Database >
static runtime::Task< std::optional< RecordID > > findRecordWith( const SHA256& sha256, Database& db )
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
				 .template rows< RecordID >()
	};

	if ( rows.empty() ) co_return std::nullopt;
	co_return std::get< 0 >( rows.row( 0 ) );
}

template < typename Database >
static runtime::Task< std::expected< RecordID, std::string > > createRecordWith( const SHA256& sha256, Database& db )
{
	const auto existing { co_await findRecordWith( sha256, db ) };
	if ( existing ) co_return *existing;

	db::DBBindings bindings {};
	bindings.bind( std::vector< std::byte > { sha256.data().begin(), sha256.data().end() } );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					INSERT INTO records (sha256)
					    VALUES ($1)
					ON CONFLICT (sha256)
					    DO SELECT
					RETURNING record_id
				)SQL",
				std::move( bindings ) )
			.template rows< RecordID >()
	};

	if ( rows.empty() ) co_return std::unexpected( std::format( "Failed to insert record {}", sha256.hex() ) );

	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task< std::optional< RecordID > > recordForHash( const SHA256& sha256, db::DBContext& db )
{
	co_return co_await findRecordWith( sha256, db );
}

runtime::Task< std::expected< RecordID, std::string > > ensureRecord( const SHA256& sha256, db::DBContext& db )
{
	co_return co_await createRecordWith( sha256, db );
}

runtime::Task< std::expected< RecordID, std::string > > ensureRecord(
	const SHA256& sha256,
	db::DBTransaction& transaction )
{
	co_return co_await createRecordWith( sha256, transaction );
}

runtime::Task<> addRecordTagMappings(
	DBContext& db,
	const RecordID record_id,
	const std::vector< TagID >& tag_ids,
	const TagDomainID tag_domain_id )
{
	DBBindings bindings;
	bindings.bind( record_id );
	bindings.bind( tag_ids );
	bindings.bind( tag_domain_id );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
			INSERT INTO tag_mappings (record_id, tag_id, tag_domain_id)
			SELECT $1, tag_id, $3
			FROM UNNEST($2) AS tags(tag_id)
			ON CONFLICT DO NOTHING
		)SQL",
			std::move( bindings ) )
		.result();
}

} // namespace idhan::db
