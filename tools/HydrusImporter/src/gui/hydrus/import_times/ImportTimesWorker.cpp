#include "ImportTimesWorker.hpp"

#include <moc_ImportTimesWorker.cpp>

#include <QFuture>

#include <idhan/IDHANClient.hpp>

#include <algorithm>
#include <format>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "hydrus/HydrusConstants_gen.hpp"
#include "sqlitehelper/Query.hpp"
#include "sqlitehelper/Transaction.hpp"
#include "sqlitehelper/TransactionBaseCoro.hpp"

ImportTimesWorker::ImportTimesWorker( QObject* parent, idhan::hydrus::HydrusImporter* importer ) :
  QObject( parent ),
  QRunnable(),
  m_importer( importer )
{
	this->setAutoDelete( false );
}

void ImportTimesWorker::preprocess()
{
	emit statusMessage( "Finding the Hydrus local file storage service" );

	std::optional< std::int64_t > service_id {};
	{
		idhan::hydrus::TransactionBase client_tr { m_importer->client_db };
		client_tr << "SELECT service_id FROM services WHERE service_type = ?"
		          << static_cast< std::int64_t >( idhan::hydrus::gen_constants::HYDRUS_LOCAL_FILE_STORAGE )
		    >> service_id;
	}

	if ( !service_id ) throw std::runtime_error( "Hydrus database has no local file storage service" );

	const auto columnsFor = [ this ]( const std::string& table )
	{
		std::vector< std::string > columns;
		idhan::hydrus::TransactionBase client_tr { m_importer->client_db };
		client_tr << std::format( "SELECT name FROM pragma_table_info('{}')", table ) >>
			[ &columns ]( const std::string_view name ) { columns.emplace_back( name ); };
		return columns;
	};
	const auto timestamp = []( const auto& columns, const std::string& name )
	{
		if ( std::ranges::contains( columns, name + "_ms" ) ) return name + "_ms / 1000";
		if ( std::ranges::contains( columns, name ) ) return name;
		return std::string { "NULL" };
	};

	const auto current { std::format( "current_files_{}", *service_id ) };
	const auto imported { timestamp( columnsFor( current ), "timestamp" ) };
	if ( imported == "NULL" ) throw std::runtime_error( std::format( "{} has no import timestamp column", current ) );

	const bool has_size { std::ranges::contains( columnsFor( "files_info" ), std::string { "size" } ) };
	const auto size_sql { has_size ? "MAX(0, COALESCE(f.size, 0))" : "0" };
	const auto info_join { has_size ? "LEFT JOIN files_info f USING (hash_id)" : "" };
	m_history_query = std::format(
		"SELECT c.hash_id, {0}, NULL, {1} FROM {2} c {3} WHERE {0} >= 0", imported, size_sql, current, info_join );

	const auto deleted { std::format( "deleted_files_{}", *service_id ) };
	const auto columns { columnsFor( deleted ) };
	if ( !columns.empty() )
	{
		// A deletion can be recorded for a hash that was never imported. A local
		// domain may still have the import date when the storage service lost it.
		std::vector< std::int64_t > domains;
		{
			idhan::hydrus::TransactionBase client_tr { m_importer->client_db };
			client_tr << "SELECT service_id FROM services WHERE service_type IN (?, ?) ORDER BY service_id"
			          << static_cast< std::int64_t >( idhan::hydrus::gen_constants::COMBINED_LOCAL_FILE_DOMAINS )
			          << static_cast< std::int64_t >( idhan::hydrus::gen_constants::LOCAL_FILE_DOMAIN )
			    >> [ &domains ]( const std::int64_t id ) { domains.push_back( id ); };
		}
		{
			idhan::hydrus::TransactionBase master_tr { m_importer->master_db };
			master_tr << "SELECT EXISTS(SELECT 1 FROM pragma_table_info('local_hashes') WHERE name = 'hash_id')"
			    >> m_has_local_hashes;
		}

		std::string original { "COALESCE(" + timestamp( columns, "original_timestamp" ) };
		for ( const auto domain : domains )
		{
			const auto table { std::format( "deleted_files_{}", domain ) };
			const auto date { timestamp( columnsFor( table ), "original_timestamp" ) };
			if ( date == "NULL" ) continue;
			original += std::format( ", (SELECT {} FROM {} AS domain WHERE domain.hash_id = d.hash_id)", date, table );
		}
		original += ", NULL)";

		const auto removed { timestamp( columns, "timestamp" ) };
		// Storage includes trash. Only a storage deletion with no current row qualifies.
		// For undated deletions record when IDHAN first receives the marker.
		m_history_query += std::format(
			" UNION ALL SELECT d.hash_id, {0}, CASE WHEN {1} >= 0 THEN {1} ELSE CAST(strftime('%s','now') AS INTEGER) END, {2} "
			"FROM {3} d {4} WHERE NOT EXISTS (SELECT 1 FROM {5} c WHERE c.hash_id = d.hash_id)",
			original,
			removed,
			size_sql,
			deleted,
			info_join,
			current );
	}

	emit statusMessage( "Counting Hydrus import times and deletion markers" );
	std::size_t file_count {};
	{
		idhan::hydrus::TransactionBase client_tr { m_importer->client_db };
		client_tr << std::format( "SELECT COUNT(*) FROM ({})", m_history_query ) >> file_count;
	}

	emit processedMaxFiles( file_count );
}

std::int64_t ImportTimesWorker::flushImportTimes( std::vector< HistoryEntry >& batch )
{
	std::string sql { "SELECT hash_id, hex(hash), " };
	const bool check_local {
		m_has_local_hashes
		&& std::ranges::any_of(
			batch,
			[]( const HistoryEntry& entry ) { return entry.deleted && ( !entry.imported || *entry.imported < 0 ); } )
	};
	sql += check_local ? "EXISTS(SELECT 1 FROM local_hashes l WHERE l.hash_id = hashes.hash_id)" : "0";
	sql += " FROM hashes WHERE hash_id IN (";
	for ( std::size_t index = 0; index < batch.size(); ++index )
	{
		if ( index > 0 ) sql += ", ";
		sql += "?";
	}
	sql += ")";

	struct HashInfo
	{
		std::string sha256;
		bool has_local_hashes;
	};

	std::unordered_map< idhan::hydrus::HashID, HashInfo > hashes {};
	hashes.reserve( batch.size() );
	{
		idhan::hydrus::TransactionBase master_tr { m_importer->master_db };
		auto binder = master_tr << sql;
		for ( const auto& entry : batch ) binder << entry.hash_id;

		binder >> [ &hashes ]( const idhan::hydrus::HashID hash_id, const std::string_view hash, const bool local )
		{
			if ( hash.size() != 256 / 8 * 2 ) return;
			hashes.emplace( hash_id, HashInfo { std::string( hash ), local } );
		};
	}

	std::vector< idhan::StoredFileHistory > import_times {};
	std::vector< idhan::DeletedFileHistory > deleted;
	for ( const auto& [ hash_id, imported, removed, size ] : batch )
	{
		const auto hash { hashes.find( hash_id ) };
		if ( hash == hashes.end() ) continue;
		auto& [ sha256, has_local_hashes ] { hash->second };
		if ( removed )
		{
			// files_info can come from a remote repository. Extra hashes are calculated locally.
			const bool known_import { imported && *imported >= 0 };
			if ( !known_import && !has_local_hashes ) continue;
			const auto date { known_import && *imported <= *removed ? imported : std::nullopt };
			deleted.push_back( { std::move( sha256 ), date, *removed, size } );
		}
		else if ( imported )
			import_times.emplace_back( std::move( sha256 ), *imported, size );
	}
	batch.clear();

	auto& client { idhan::IDHANClient::instance() };
	std::int64_t updated {};
	if ( !import_times.empty() )
	{
		emit statusMessage( QString( "Applying %L1 import times" ).arg( import_times.size() ) );
		updated += client.importStoredHistory( import_times ).result();
	}
	if ( !deleted.empty() )
	{
		emit statusMessage( QString( "Importing %L1 deletion markers" ).arg( deleted.size() ) );
		updated += client.importDeletedHistory( deleted ).result();
	}
	return updated;
}

void ImportTimesWorker::process()
{
	constexpr std::size_t BATCH_SIZE { 1000 };
	emit statusMessage( "Reading Hydrus import times and deletion markers" );

	idhan::hydrus::TransactionBaseCoro client_tr { m_importer->client_db };
	using Timestamp = std::optional< std::int64_t >;
	idhan::hydrus::Query< idhan::hydrus::HashID, Timestamp, Timestamp, std::int64_t > files {
		client_tr, m_history_query
	};

	std::vector< HistoryEntry > batch;
	batch.reserve( BATCH_SIZE );
	std::size_t processed {};
	std::size_t updated {};
	const auto flush = [ & ]
	{
		processed += batch.size();
		updated += static_cast< std::size_t >( flushImportTimes( batch ) );
		emit processedFiles( processed, updated );
	};

	for ( const auto& [ hash_id, imported, deleted, size ] : files )
	{
		batch.push_back( { hash_id, imported, deleted, size } );
		if ( batch.size() == BATCH_SIZE ) flush();
	}
	if ( !batch.empty() ) flush();
}

void ImportTimesWorker::run()
{
	try
	{
		if ( !m_preprocessed )
		{
			preprocess();
			m_preprocessed = true;
			emit preprocessingFinished( true );
			return;
		}

		process();
		emit finished();
	}
	catch ( std::exception& e )
	{
		idhan::logging::error( e.what() );
		emit errorOccurred( QString::fromStdString( e.what() ) );
		if ( !m_preprocessed ) emit preprocessingFinished( false );
	}
	catch ( ... )
	{
		idhan::logging::error( "Unknown exception in ImportTimesWorker" );
		emit errorOccurred( "Unknown exception during file history import" );
		if ( !m_preprocessed ) emit preprocessingFinished( false );
	}
}
