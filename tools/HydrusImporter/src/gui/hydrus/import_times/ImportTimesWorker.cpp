#include "ImportTimesWorker.hpp"

#include <moc_ImportTimesWorker.cpp>

#include <QFuture>

#include <idhan/IDHANClient.hpp>

#include <algorithm>
#include <format>
#include <optional>
#include <ranges>
#include <string_view>
#include <unordered_map>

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

	m_files_table = std::format( "current_files_{}", *service_id );

	std::vector< std::string > columns {};
	{
		idhan::hydrus::TransactionBase client_tr { m_importer->client_db };
		client_tr << std::format( "SELECT name FROM pragma_table_info('{}')", m_files_table ) >>
			[ &columns ]( const std::string_view name ) { columns.emplace_back( name ); };
	}

	if ( std::ranges::contains( columns, std::string_view { "timestamp_ms" } ) )
	{
		m_timestamp_column = "timestamp_ms";
		m_timestamp_divisor = 1000;
	}
	else if ( std::ranges::contains( columns, std::string_view { "timestamp" } ) )
	{
		m_timestamp_column = "timestamp";
		m_timestamp_divisor = 1;
	}
	else
		throw std::runtime_error( std::format( "{} has no import timestamp column", m_files_table ) );

	emit statusMessage( "Counting files with import times in Hydrus" );

	std::size_t file_count { 0 };
	{
		idhan::hydrus::TransactionBase client_tr { m_importer->client_db };
		client_tr << std::format( "SELECT COUNT(*) FROM {} WHERE {} IS NOT NULL", m_files_table, m_timestamp_column )
		    >> file_count;
	}

	emit processedMaxFiles( file_count );
}

std::int64_t ImportTimesWorker::flushImportTimes(
	std::vector< std::pair< idhan::hydrus::HashID, std::int64_t > >& batch )
{
	std::string sql { "SELECT hash_id, hex(hash) FROM hashes WHERE hash_id IN (" };
	for ( std::size_t index = 0; index < batch.size(); ++index )
	{
		if ( index > 0 ) sql += ", ";
		sql += "?";
	}
	sql += ")";

	std::unordered_map< idhan::hydrus::HashID, std::string > hashes {};
	hashes.reserve( batch.size() );
	{
		idhan::hydrus::TransactionBase master_tr { m_importer->master_db };
		auto binder = master_tr << sql;
		for ( const auto& hash_id : batch | std::views::keys ) binder << hash_id;

		binder >> [ &hashes ]( const idhan::hydrus::HashID hash_id, const std::string_view hash )
		{
			if ( hash.size() != 256 / 8 * 2 ) return;
			hashes.emplace( hash_id, std::string( hash ) );
		};
	}

	std::vector< std::pair< std::string, std::int64_t > > import_times {};
	import_times.reserve( batch.size() );

	for ( const auto& [ hash_id, timestamp ] : batch )
	{
		const auto hash_it { hashes.find( hash_id ) };
		if ( hash_it == hashes.end() ) continue;

		import_times.emplace_back( std::move( hash_it->second ), timestamp / m_timestamp_divisor );
	}

	batch.clear();

	if ( import_times.empty() ) return 0;

	emit statusMessage( QString( "Waiting for server to apply %L1 import times" ).arg( import_times.size() ) );

	auto future { idhan::IDHANClient::instance().setImportTimes( import_times ) };
	future.waitForFinished();

	return future.result();
}

void ImportTimesWorker::process()
{
	constexpr std::size_t BATCH_SIZE { 1000 };

	emit statusMessage( "Reading import times from Hydrus" );

	idhan::hydrus::TransactionBaseCoro client_tr { m_importer->client_db };

	idhan::hydrus::Query< idhan::hydrus::HashID, std::int64_t > files {
		client_tr,
		std::format(
			"SELECT hash_id, {0} FROM {1} WHERE {0} IS NOT NULL ORDER BY hash_id", m_timestamp_column, m_files_table )
	};

	std::vector< std::pair< idhan::hydrus::HashID, std::int64_t > > batch {};
	batch.reserve( BATCH_SIZE );

	std::size_t processed { 0 };
	std::size_t updated { 0 };

	for ( const auto& [ hash_id, timestamp ] : files )
	{
		batch.emplace_back( hash_id, timestamp );
		if ( batch.size() < BATCH_SIZE ) continue;

		processed += batch.size();
		updated += static_cast< std::size_t >( flushImportTimes( batch ) );
		emit processedFiles( processed, updated );
	}

	if ( !batch.empty() )
	{
		processed += batch.size();
		updated += static_cast< std::size_t >( flushImportTimes( batch ) );
		emit processedFiles( processed, updated );
	}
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
		emit errorOccurred( "Unknown exception during import time import" );
		if ( !m_preprocessed ) emit preprocessingFinished( false );
	}
}
