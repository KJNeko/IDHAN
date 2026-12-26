#include "PTRImportWorker.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFuture>
#include <QLocale>
#include <QSaveFile>
#include <QTemporaryDir>

#include <json/json.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <span>
#include <sstream>
#include <string_view>
#include <thread>
#include <type_traits>

#include "TagIdCache.hpp"
#include "idhan/IDHANClient.hpp"
#include "ptr/PTRConstants.hpp"
#include "ptr/PTRFileParser.hpp"
#include "ptr/flatten/ChunkFormat.hpp"
#include "ptr/flatten/HexEncode.hpp"
#include "ptr/flatten/Manifest.hpp"
#include "ptr/flatten/RunFlatten.hpp"
#include "splitTag.hpp"

namespace idhan::hydrus::ptr
{

//! Bound outstanding payloads and drain submitted work before reporting failure.
template <
	std::size_t batch = PTRImportWorker::BATCH_SIZE,
	typename Launch,
	typename Progress,
	typename Assign = std::nullptr_t >
static void runBatches(
	std::size_t size,
	const std::atomic< bool >& cancelled,
	Launch launch,
	Progress report,
	Assign assign = nullptr,
	bool allow_missing = false )
{
	if ( !size || cancelled ) return;
	const auto total = ( size + batch - 1 ) / batch;
	auto next_report = std::chrono::steady_clock::now() + std::chrono::milliseconds( 125 );
	constexpr std::size_t window = 12;
	using Future = std::invoke_result_t< Launch, std::size_t, std::size_t >;

	struct Request
	{
		std::size_t start;
		Future future;
	};

	std::deque< Request > pending;
	std::size_t next {}, done {};
	std::exception_ptr failure;
	while ( !pending.empty() || ( next < size && !cancelled && !failure ) )
	{
		try
		{
			while ( next < size && pending.size() < window && !cancelled && !failure )
			{
				const auto end = std::min( next + batch, size );
				pending.push_back( { next, launch( next, end ) } );
				next = end;
			}
			if ( !done && !failure ) report( 0, total );
		}
		catch ( ... )
		{
			failure = std::current_exception();
		}
		if ( pending.empty() ) break;
		// Refill the window from completed requests even if an earlier one is slow.
		auto ready = std::ranges::find_if( pending, []( const auto& req ) { return req.future.isFinished(); } );
		if ( ready == pending.end() ) ready = pending.begin();
		auto [ start, future ] = std::move( *ready );
		pending.erase( ready );
		try
		{
			future.waitForFinished();
			if ( future.isCanceled() ) throw std::runtime_error( "Server request cancelled" );
			if ( failure ) continue;
			if constexpr ( !std::is_same_v< Assign, std::nullptr_t > )
			{
				const auto values = future.takeResult();

				if ( values.size() != std::min( batch, size - start ) )
					throw std::runtime_error( "Incomplete ID batch" );
				for ( std::size_t i = 0; i < values.size(); ++i )
				{
					if ( !allow_missing && values[ i ] == 0 )
						throw std::runtime_error( "Server returned an unresolved ID" );
					assign( start + i, values[ i ] );
				}
			}
			++done;
			const auto now = std::chrono::steady_clock::now();
			if ( done == total || now >= next_report )
			{
				report( done, total );
				next_report = now + std::chrono::milliseconds( 125 );
			}
		}
		catch ( ... )
		{
			if ( !failure ) failure = std::current_exception();
		}
	}
	if ( failure ) std::rethrow_exception( failure );
}

static void waitForRelationship( QFuture< void > request )
{
	request.waitForFinished();
	if ( request.isCanceled() ) throw std::runtime_error( "Server request cancelled" );
}

static bool isRelationshipRejection( std::string_view message, std::span< const std::pair< TagID, TagID > > batch )
{
	if ( message.contains( "Cycle detected" ) || message.contains( "Conflicting alias targets" )
	     || message.contains( "Cannot alias a tag to itself" ) || message.contains( "Cannot parent a tag to itself" ) )
		return true;

	// A missing domain must stop the import. Only recover a missing tag in this request.
	return std::ranges::any_of(
		batch,
		[ message ]( const auto& pair )
		{
			const auto [ first, second ] = pair;
			return message.contains( std::format( "Tag {} does not exist", first ) )
		        || message.contains( std::format( "Tag {} does not exist", second ) );
		} );
}

void PTRImportWorker::applyRelationships(
	TagDomainID domain,
	RelationKind kind,
	EventOp op,
	const std::vector< TagPair >& pairs,
	ContentStats& stats,
	const QString& prefix )
{
	if ( pairs.empty() || m_cancelled ) return;

	const bool parents = kind == RelationKind::Parent;
	const bool add = op == EventOp::Add;
	const auto label = prefix
	                 + ( parents ? ( add ? tr( "Adding parents" ) : tr( "Removing parents" ) ) :
	                               ( add ? tr( "Adding aliases" ) : tr( "Removing aliases" ) ) );
	const auto path = parents ? ( add ? "/tags/parents/create" : "/tags/parents/remove" ) :
	                            ( add ? "/tags/alias/create" : "/tags/alias/remove" );
	auto& accepted = parents ? ( add ? stats.parents_added : stats.parents_removed ) :
	                           ( add ? stats.aliases_added : stats.aliases_removed );
	auto& client = IDHANClient::instance();
	int processed = 0;
	const auto total = static_cast< int >( pairs.size() );
	emit subProgress( processed, total, label, path );

	const auto submit = [ & ]( auto& retry, std::span< const TagPair > batch ) -> void
	{
		if ( m_cancelled ) return;

		try
		{
			std::vector< TagPair > request( batch.begin(), batch.end() );
			if ( parents )
			{
				// PTR stores child first, the client expects parent first.
				for ( auto& [ child, parent ] : request ) std::swap( child, parent );
				waitForRelationship(
					add ? client.createParentRelationship( domain, request ) :
						  client.removeParentRelationship( domain, request ) );
			}
			else
				waitForRelationship(
					add ? client.createAliasRelationship( domain, request ) :
						  client.removeAliasRelationship( domain, request ) );

			accepted += static_cast< int >( batch.size() );
		}
		catch ( const std::runtime_error& error )
		{
			if ( !isRelationshipRejection( error.what(), batch ) ) throw;

			// A rejected transaction commits nothing. Retry both halves in input order
			// because the server may only identify the affected domain.
			if ( batch.size() > 1 )
			{
				const auto middle = batch.size() / 2;
				retry( retry, batch.first( middle ) );
				retry( retry, batch.subspan( middle ) );
				return;
			}

			const auto [ first, second ] = batch.front();
			++m_skipped_relationships;
			reportWarning( tr( "%1: skipped %2 → %3 in domain %4. %5" )
			                   .arg( label )
			                   .arg( first )
			                   .arg( second )
			                   .arg( domain )
			                   .arg( QString::fromUtf8( error.what() ) ) );
		}

		processed += static_cast< int >( batch.size() );
		emit subProgress( processed, total, label, path );
	};

	for ( const auto batch : pairs | std::views::chunk( BATCH_SIZE ) )
	{
		if ( m_cancelled ) return;
		submit( submit, batch );
	}
}

PTRImportWorker::PTRImportWorker(
	const std::filesystem::path& ptr_directory,
	bool stored_files_only,
	QObject* parent ) :
  QObject( parent ),
  QRunnable(),
  m_ptr_directory( ptr_directory ),
  m_stored_files_only( stored_files_only )
{
	setAutoDelete( false );
	qRegisterMetaType< PTRHistoryEntry >( "PTRHistoryEntry" );
}

PTRImportWorker::~PTRImportWorker() = default;

void PTRImportWorker::reportWarning( const QString& message )
{
	spdlog::warn( "{}", message.toStdString() );
	++m_warning_count;

	// Missing definitions can generate thousands of warnings in a single file.
	// Keep every log entry but limit queued GUI updates.
	const auto now = std::chrono::steady_clock::now();
	if ( now < m_next_warning_update )
	{
		m_pending_warning = message;
		return;
	}
	m_pending_warning.clear();
	m_next_warning_update = now + std::chrono::milliseconds( 250 );
	emit warningsUpdated( m_warning_count, message );
}

void PTRImportWorker::finishRun( bool success, const QString& message )
{
	m_stored_run.reset();
	if ( !m_pending_warning.isEmpty() ) emit warningsUpdated( m_warning_count, m_pending_warning );
	emit finished( success, message );
}

void PTRImportWorker::run()
{
	spdlog::info( "PTR import worker started for directory: {}", m_ptr_directory.string() );

	try
	{
		if ( m_stored_files_only )
		{
			static std::atomic< std::uint32_t > next_run { 1 };
			auto id = next_run.fetch_add( 1, std::memory_order_relaxed );
			if ( !id ) id = next_run.fetch_add( 1, std::memory_order_relaxed );
			m_stored_run = startStoredRecordRun( id );
		}

		QLockFile lock( QString::fromStdString( ( m_ptr_directory / COMPACT_LOCK_FILENAME ).string() ) );

		emit progress( "Loading metadata..." );
		loadMetadata( lock );

		if ( m_compacted )
		{
			if ( m_manifest.chunks.empty() && m_manifest.relations_file.empty() )
			{
				finishRun( true, "No mapping or relationship changes to import." );
				return;
			}

			emit progress( "Importing compacted chunks..." );
			if ( processCompacted( ensureTagDomain() ) )
			{
				finishRun( false, "Cancelled" );
				return;
			}
		}
		else
		{
			emit progress( "Processing files in metadata order..." );
			if ( processInOrder() )
			{
				finishRun( false, "Cancelled" );
				return;
			}
		}

		auto summary = m_warning_count ? tr( "PTR import completed with warnings." ) :
		                                 tr( "PTR import completed successfully." );
		if ( !m_relationship_summary.isEmpty() ) summary += " " + m_relationship_summary;
		if ( m_skipped_relationships )
			summary += tr( " Relationship changes skipped: %1." )
			               .arg( QLocale().toString( static_cast< qulonglong >( m_skipped_relationships ) ) );
		spdlog::info( "{}", summary.toStdString() );
		finishRun( true, summary );
	}
	catch ( const std::exception& e )
	{
		spdlog::error( "PTR import failed: {}", e.what() );
		finishRun( false, QString( "Import failed: %1" ).arg( e.what() ) );
	}
}

void PTRImportWorker::loadMetadata( QLockFile& lock )
{
	const auto path = m_ptr_directory / MANIFEST_FILENAME;
	if ( std::filesystem::exists( path ) )
	{
		lock.setStaleLockTime( 0 );
		if ( !lock.tryLock() )
			throw std::runtime_error(
				"Cannot lock the compact directory. Check permissions and active imports or flattens." );

		std::ifstream file( path, std::ios::binary );
		if ( !file ) throw std::runtime_error( "Cannot open PTR manifest" );
		const std::string bytes { std::istreambuf_iterator< char >( file ), {} };
		std::istringstream input( bytes );
		m_manifest = parseManifest( input, path );
		m_manifest_digest = QCryptographicHash::hash( QByteArray::fromStdString( bytes ), QCryptographicHash::Sha256 );
		m_compacted = true;
		return;
	}

	m_metadata = loadCorpusMetadata( m_ptr_directory );

	// The downloader records which raw files it has already handed over.
	const auto meta_json_path = m_ptr_directory / "ptr_metadata.json";
	std::ifstream file( meta_json_path );
	if ( file )
	{
		Json::Value root;
		Json::CharReaderBuilder builder;
		std::string errors;
		if ( Json::parseFromStream( builder, file, &root, &errors ) )
		{
			const auto& imported = root[ "imported_files" ];
			if ( imported.isObject() )
			{
				for ( const auto& hash : imported.getMemberNames() )
				{
					if ( imported[ hash ].asBool() ) m_imported_hashes.insert( hash );
				}
			}
		}
		else
		{
			reportWarning( tr( "Could not read the imported file list. %1" ).arg( QString::fromStdString( errors ) ) );
		}
	}

	spdlog::info(
		"Loaded metadata: {} update indices, {} previously imported",
		m_metadata.updates.size(),
		m_imported_hashes.size() );
}

PTRImportWorker::DownloadStatus PTRImportWorker::readDownloadStatus()
{
	const auto meta_json_path = m_ptr_directory / "ptr_metadata.json";
	{
		std::ifstream file( meta_json_path );
		if ( file )
		{
			Json::Value root;
			Json::CharReaderBuilder builder;
			std::string errors;
			if ( Json::parseFromStream( builder, file, &root, &errors ) )
			{
				const auto state = root.get( "state", "done" ).asString();
				const auto last_sync_time = root.get( "last_sync_time", Json::Int64( 0 ) ).asInt64();
				const auto now = std::chrono::duration_cast< std::chrono::seconds >(
									 std::chrono::system_clock::now().time_since_epoch() )
				                     .count();
				const auto age = std::max< std::int64_t >( 0, now - last_sync_time );
				return { state, std::chrono::seconds( age ) };
			}
			reportWarning( tr( "Could not read downloader status. %1" ).arg( QString::fromStdString( errors ) ) );
		}
	}

	const auto meta_ptr_path = m_ptr_directory / "metadata.ptrupdate";
	std::error_code ec;
	const auto mtime = std::filesystem::last_write_time( meta_ptr_path, ec );
	if ( !ec )
	{
		const auto age = std::filesystem::file_time_type::clock::now() - mtime;
		return { "running", std::chrono::duration_cast< std::chrono::seconds >( age ) };
	}

	return { "running", std::chrono::seconds( 0 ) };
}

bool PTRImportWorker::waitForFile( const std::filesystem::path& file_path )
{
	while ( !std::filesystem::exists( file_path ) )
	{
		if ( m_cancelled ) return false;

		const auto status = readDownloadStatus();
		const bool terminal = status.state == "done" || status.state == "error" || status.state == "cancelled";
		if ( terminal )
		{
			spdlog::debug(
				"Downloader reported state '{}', giving up waiting for {}", status.state, file_path.string() );
			return false;
		}

		if ( status.heartbeat_age >= FILE_WAIT_STALL_TIMEOUT )
		{
			spdlog::warn(
				"Downloader heartbeat stale ({}s), giving up waiting for {}",
				status.heartbeat_age.count(),
				file_path.string() );
			return false;
		}

		emit progress( QString( "Waiting for downloader to fetch %1..." )
		                   .arg( QString::fromStdString( file_path.filename().string() ) ) );
		std::this_thread::sleep_for( FILE_WAIT_POLL_INTERVAL );
	}

	return true;
}

bool PTRImportWorker::processInOrder()
{
	// Sort update entries by index so we always process definitions before content that depends on them
	std::ranges::sort(
		m_metadata.updates,
		[]( const MetadataUpdateEntry& a, const MetadataUpdateEntry& b ) { return a.index < b.index; } );

	int64_t total_files = 0;
	for ( const auto& u : m_metadata.updates ) total_files += static_cast< int64_t >( u.hashes.size() );

	spdlog::info( "Processing up to {} files across {} update indices", total_files, m_metadata.updates.size() );

	emit fileProcessed( 0, static_cast< int >( total_files ) );
	const TagDomainID domain_id = ensureTagDomain();

	int64_t processed = 0;
	int64_t definitions_processed = 0;
	int64_t content_processed = 0;

	for ( std::size_t update_index = 0; update_index < m_metadata.updates.size(); ++update_index )
	{
		const auto& update_entry = m_metadata.updates[ update_index ];

		if ( m_cancelled ) return true;

		const auto update_file_count = static_cast< int64_t >( update_entry.hashes.size() );
		int64_t update_file_index = 0;
		ContentStats update_stats;
		std::unordered_set< int > unique_tag_ids;

		emit progress( QString( "Processing update %1/%2 (%3 files)" )
		                   .arg( QLocale::system().toString( static_cast< qlonglong >( update_index + 1 ) ) )
		                   .arg( QLocale::system().toString( static_cast< qlonglong >( m_metadata.updates.size() ) ) )
		                   .arg( QLocale::system().toString( update_file_count ) ) );

		for ( const auto& hash_hex : update_entry.hashes )
		{
			if ( m_cancelled ) return true;

			++processed;
			++update_file_index;

			if ( m_imported_hashes.count( hash_hex ) )
			{
				spdlog::debug( "Skipping already-imported file: {}", hash_hex );
				emit fileProcessed( static_cast< int >( processed ), static_cast< int >( total_files ) );
				continue;
			}

			const auto file_path = m_ptr_directory / ( hash_hex + ".ptrupdate" );
			if ( !std::filesystem::exists( file_path ) && !waitForFile( file_path ) )
			{
				if ( m_cancelled ) return true;

				reportWarning( tr( "Skipped missing update file %1." )
				                   .arg( QString::fromStdString( file_path.filename().string() ) ) );
				emit fileProcessed( static_cast< int >( processed ), static_cast< int >( total_files ) );
				continue;
			}

			try
			{
				auto parsed = parseUpdateFile( file_path );

				QString prefix = QString( "Update %1: file %2/%3" )
				                     .arg( QLocale::system().toString( update_entry.index ) )
				                     .arg( QLocale::system().toString( update_file_index ) )
				                     .arg( QLocale::system().toString( update_file_count ) );

				if ( auto* defs = std::get_if< DefinitionsUpdate >( &parsed ) )
				{
					spdlog::trace(
						"Definitions [{}]: {} hashes, {} tags",
						hash_hex,
						defs->hash_ids_to_hashes.size(),
						defs->tag_ids_to_tags.size() );

					for ( auto& [ hash_id, hex ] : defs->hash_ids_to_hashes )
						m_tables.hash_id_to_sha256[ hash_id ] = std::move( hex );

					for ( auto& [ tag_id, tag ] : defs->tag_ids_to_tags )
						m_tables.tag_id_to_tag[ tag_id ] = std::move( tag );

					++definitions_processed;

					emit progress(
						QString( "%1 - definitions (%2 hashes, %3 tags known)" )
							.arg( prefix )
							.arg(
								QLocale::system().toString(
									static_cast< qlonglong >( m_tables.hash_id_to_sha256.size() ) ) )
							.arg(
								QLocale::system().toString(
									static_cast< qlonglong >( m_tables.tag_id_to_tag.size() ) ) ) );
				}
				else if ( auto* content = std::get_if< ContentUpdate >( &parsed ) )
				{
					spdlog::debug(
						"Content [{}]: {} mappings ({} delete), {} parents ({} delete), {} siblings ({} delete)",
						hash_hex,
						content->mappings_add.size(),
						content->mappings_delete.size(),
						content->tag_parents_add.size(),
						content->tag_parents_delete.size(),
						content->tag_siblings_add.size(),
						content->tag_siblings_delete.size() );

					auto file_stats = processSingleContentFile( hash_hex, *content, domain_id, prefix, unique_tag_ids );
					update_stats.records_created += file_stats.records_created;
					update_stats.mappings_added += file_stats.mappings_added;
					update_stats.mappings_removed += file_stats.mappings_removed;
					update_stats.parents_added += file_stats.parents_added;
					update_stats.parents_removed += file_stats.parents_removed;
					update_stats.aliases_added += file_stats.aliases_added;
					update_stats.aliases_removed += file_stats.aliases_removed;
					++content_processed;
				}
			}
			catch ( const std::exception& e )
			{
				spdlog::error( "Failed to process {}: {}", hash_hex, e.what() );
				throw;
			}

			emit fileProcessed( static_cast< int >( processed ), static_cast< int >( total_files ) );
		}

		update_stats.tag_count = static_cast< int >( unique_tag_ids.size() );

		PTRHistoryEntry history_entry;
		history_entry.update_index = update_entry.index;
		history_entry.file_count = update_file_count;
		history_entry.stats = update_stats;
		emit updateCompleted( history_entry );
	}

	spdlog::info(
		"PTR import pass complete: {} definitions files, {} content files processed",
		definitions_processed,
		content_processed );
	return false;
}

QFuture< std::vector< RecordID > > PTRImportWorker::resolveMappingRecords( const std::vector< std::string >& hashes )
	const
{
	return resolveRecords( IDHANClient::instance(), hashes, m_stored_run );
}

ContentStats PTRImportWorker::processSingleContentFile(
	const std::string& hash_hex,
	const ContentUpdate& content,
	const TagDomainID domain_id,
	const QString& progress_prefix,
	std::unordered_set< int >& unique_tag_ids )
{
	ContentStats stats;

	emit progress( progress_prefix + " - Analyzing..." );
	spdlog::trace( "Processing content file: {}", hash_hex );

	std::unordered_set< int > all_hash_ids;
	for ( const auto& mapping : content.mappings_add ) all_hash_ids.insert_range( mapping.hash_ids );
	for ( const auto& mapping : content.mappings_delete ) all_hash_ids.insert_range( mapping.hash_ids );

	std::unordered_set< int > all_tag_ids;
	for ( const auto& [ child_id, parent_id ] : content.tag_parents_add )
	{
		all_tag_ids.insert( child_id );
		all_tag_ids.insert( parent_id );
	}
	for ( const auto& [ child_id, parent_id ] : content.tag_parents_delete )
	{
		all_tag_ids.insert( child_id );
		all_tag_ids.insert( parent_id );
	}
	for ( const auto& [ bad_id, good_id ] : content.tag_siblings_add )
	{
		all_tag_ids.insert( bad_id );
		all_tag_ids.insert( good_id );
	}
	for ( const auto& [ bad_id, good_id ] : content.tag_siblings_delete )
	{
		all_tag_ids.insert( bad_id );
		all_tag_ids.insert( good_id );
	}

	std::vector< std::string > hash_hexes;
	std::vector< int > hash_ids;
	hash_hexes.reserve( all_hash_ids.size() );
	hash_ids.reserve( all_hash_ids.size() );
	for ( const auto& hid : all_hash_ids )
	{
		const auto it = m_tables.hash_id_to_sha256.find( hid );
		if ( it == m_tables.hash_id_to_sha256.end() )
		{
			reportWarning( tr( "Skipped missing hash definition %1." ).arg( hid ) );
			continue;
		}
		if ( it->second.size() != 64 )
		{
			reportWarning(
				tr( "Skipped invalid hash %1 (%2 characters, expected 64)." ).arg( hid ).arg( it->second.size() ) );
			continue;
		}
		hash_ids.push_back( hid );
		hash_hexes.push_back( it->second );
	}

	if ( m_cancelled ) return stats;

	std::unordered_map< int, RecordID > record_ids;
	record_ids.reserve( hash_hexes.size() );

	{
		runBatches(
			hash_hexes.size(),
			m_cancelled,
			[ & ]( const std::size_t s, const std::size_t e )
			{
				return resolveMappingRecords(
					std::vector< std::string >(
						hash_hexes.begin() + static_cast< std::ptrdiff_t >( s ),
						hash_hexes.begin() + static_cast< std::ptrdiff_t >( e ) ) );
			},
			[ & ]( const std::size_t done, const std::size_t total )
			{
				emit subProgress(
					static_cast< int >( done ),
					static_cast< int >( total ),
					progress_prefix + " - resolving records",
					m_stored_files_only ? "/records/stored" : "/records/create" );
			},
			[ & ]( const std::size_t i, const RecordID rid )
			{
				if ( !rid ) return;
				record_ids.emplace( hash_ids[ i ], rid );
				++stats.records_created;
			},
			m_stored_files_only );
	}
	if ( m_cancelled ) return stats;

	const auto collectMappings = [ & ]( const auto& mappings, int& count )
	{
		std::unordered_map< int, std::vector< int > > by_hash;
		for ( const auto& mapping : mappings )
		{
			for ( const auto hid : mapping.hash_ids )
			{
				if ( m_stored_files_only && !record_ids.contains( hid ) ) continue;
				by_hash[ hid ].push_back( mapping.tag_id );
				all_tag_ids.insert( mapping.tag_id );
				++count;
			}
		}
		return by_hash;
	};
	auto hash_to_tags = collectMappings( content.mappings_add, stats.mappings_added );
	auto hash_to_tags_delete = collectMappings( content.mappings_delete, stats.mappings_removed );
	unique_tag_ids.insert_range( all_tag_ids );

	std::vector< std::pair< std::string, std::string > > tag_pairs;
	std::vector< int > translated_tag_ids; // parallel to tag_pairs: same index, same position
	tag_pairs.reserve( all_tag_ids.size() );
	translated_tag_ids.reserve( all_tag_ids.size() );
	for ( const auto& tid : all_tag_ids )
	{
		const auto it = m_tables.tag_id_to_tag.find( tid );
		if ( it == m_tables.tag_id_to_tag.end() )
		{
			reportWarning( tr( "Skipped missing tag definition %1." ).arg( tid ) );
			continue;
		}
		tag_pairs.push_back( splitTag( it->second ) );
		translated_tag_ids.push_back( tid );
	}

	spdlog::trace( "{} hashes, {} tags translated", hash_hexes.size(), tag_pairs.size() );

	std::unordered_map< int, TagID > tag_id_to_idhan_id;
	tag_id_to_idhan_id.reserve( tag_pairs.size() );
	{
		TagRequestStats tag_stats;
		int resolved = 0;
		runBatches(
			tag_pairs.size(),
			m_cancelled,
			[ & ]( const std::size_t s, const std::size_t e )
			{
				return resolveTags(
					IDHANClient::instance(),
					std::vector< std::pair< std::string, std::string > >(
						tag_pairs.begin() + static_cast< std::ptrdiff_t >( s ),
						tag_pairs.begin() + static_cast< std::ptrdiff_t >( e ) ),
					&tag_stats );
			},
			[ & ]( std::size_t, std::size_t )
			{
				emit tagProgress(
					resolved,
					static_cast< int >( tag_pairs.size() ),
					progress_prefix + " - resolving tags",
					tag_stats.requests,
					tag_stats.submitted,
					tag_stats.cached,
					tag_stats.last_size );
			},
			[ & ]( const std::size_t i, const TagID tid )
			{
				++resolved;
				if ( i < translated_tag_ids.size() ) tag_id_to_idhan_id[ translated_tag_ids[ i ] ] = tid;
			} );
		spdlog::trace( "Phase A: {} records, {} tags registered", stats.records_created, tag_id_to_idhan_id.size() );
	}

	if ( m_cancelled ) return stats;

	const auto buildRecordTagSets = [ & ]( auto& hash_to_tagids )
	{
		std::vector< RecordID > recs;
		std::vector< std::vector< TagID > > sets;
		recs.reserve( hash_to_tagids.size() );
		sets.reserve( hash_to_tagids.size() );
		for ( auto& [ hid, tid_set ] : hash_to_tagids )
		{
			std::ranges::sort( tid_set );
			tid_set.erase( std::ranges::unique( tid_set ).begin(), tid_set.end() );
			const auto rec_it = record_ids.find( hid );
			if ( rec_it == record_ids.end() ) continue;

			std::vector< TagID > ids;
			ids.reserve( tid_set.size() );
			for ( const auto& tid : tid_set )
			{
				const auto it = tag_id_to_idhan_id.find( tid );
				if ( it != tag_id_to_idhan_id.end() ) ids.push_back( it->second );
			}
			if ( !ids.empty() )
			{
				recs.push_back( rec_it->second );
				sets.push_back( std::move( ids ) );
			}
		}
		return std::pair { std::move( recs ), std::move( sets ) };
	};

	const auto apply = [ & ]( const auto& raw, RelationKind kind, EventOp op )
	{
		std::vector< TagPair > pairs;
		pairs.reserve( raw.size() );
		for ( const auto& [ a, b ] : raw )
		{
			if ( m_cancelled ) return;
			const auto ia = tag_id_to_idhan_id.find( a );
			const auto ib = tag_id_to_idhan_id.find( b );
			if ( ia != tag_id_to_idhan_id.end() && ib != tag_id_to_idhan_id.end() )
				pairs.emplace_back( ia->second, ib->second );
		}
		applyRelationships( domain_id, kind, op, pairs, stats, progress_prefix + " - " );
	};

	apply( content.tag_parents_delete, RelationKind::Parent, EventOp::Delete );
	apply( content.tag_siblings_delete, RelationKind::Alias, EventOp::Delete );
	apply( content.tag_parents_add, RelationKind::Parent, EventOp::Add );
	apply( content.tag_siblings_add, RelationKind::Alias, EventOp::Add );
	if ( m_cancelled ) return stats;

	auto add_mappings = buildRecordTagSets( hash_to_tags );
	auto& add_recs = add_mappings.first;
	auto& add_sets = add_mappings.second;
	auto del_mappings = buildRecordTagSets( hash_to_tags_delete );
	auto& del_recs = del_mappings.first;
	auto& del_sets = del_mappings.second;

	const auto report = [ & ]( const QString& action, const QString& path )
	{
		return [ this, status = progress_prefix + " - " + action, path ]( std::size_t done, std::size_t total )
		{ emit subProgress( static_cast< int >( done ), static_cast< int >( total ), status, path ); };
	};

	runBatches(
		add_recs.size(),
		m_cancelled,
		[ & ]( const std::size_t s, const std::size_t e )
		{
			std::vector< RecordID >
				br( add_recs.begin() + static_cast< std::ptrdiff_t >( s ),
				    add_recs.begin() + static_cast< std::ptrdiff_t >( e ) );
			std::vector< std::vector< TagID > >
				bs( std::make_move_iterator( add_sets.begin() + static_cast< std::ptrdiff_t >( s ) ),
				    std::make_move_iterator( add_sets.begin() + static_cast< std::ptrdiff_t >( e ) ) );
			return IDHANClient::instance().addTags( std::move( br ), domain_id, std::move( bs ) );
		},
		report( "adding mappings", "/records/tags/add" ) );
	runBatches(
		del_recs.size(),
		m_cancelled,
		[ & ]( const std::size_t s, const std::size_t e )
		{
			std::vector< RecordID >
				br( del_recs.begin() + static_cast< std::ptrdiff_t >( s ),
				    del_recs.begin() + static_cast< std::ptrdiff_t >( e ) );
			std::vector< std::vector< TagID > >
				bs( std::make_move_iterator( del_sets.begin() + static_cast< std::ptrdiff_t >( s ) ),
				    std::make_move_iterator( del_sets.begin() + static_cast< std::ptrdiff_t >( e ) ) );
			return IDHANClient::instance().removeTags( std::move( br ), domain_id, std::move( bs ) );
		},
		report( "removing mappings", "/records/tags/remove" ) );
	emit progress( progress_prefix + " - Done" );
	spdlog::debug( "Finished processing content file: {}", hash_hex );
	return stats;
}

TagDomainID PTRImportWorker::ensureTagDomain()
{
	auto& client = IDHANClient::instance();
	const std::string domain_name = "public tag repository";

	TagDomainID domain_id = 0;

	auto existing = client.getTagDomain( domain_name );
	existing.waitForFinished();
	if ( const auto result = existing.result(); result.has_value() )
	{
		domain_id = result.value();
		spdlog::info( "Using existing tag domain: {} (id={})", domain_name, domain_id );
	}
	else
	{
		auto created = client.createTagDomain( domain_name );
		created.waitForFinished();
		domain_id = created.result();
		spdlog::info( "Created new tag domain: {} (id={})", domain_name, domain_id );
	}

	if ( domain_id == TagDomainID( 0 ) )
		throw std::runtime_error( "Failed to get or create tag domain '" + domain_name + "'" );

	return domain_id;
}

void PTRImportWorker::loadImportedChunks()
{
	std::ifstream file( m_checkpoint );
	if ( !file ) return;

	Json::Value root;
	Json::CharReaderBuilder builder;
	std::string errors;
	if ( !Json::parseFromStream( builder, file, &root, &errors ) )
	{
		reportWarning( tr( "Could not read the PTR checkpoint. %1" ).arg( QString::fromStdString( errors ) ) );
		return;
	}

	if ( !root.isArray() ) return;
	for ( const auto& entry : root )
	{
		if ( entry.isString() ) m_imported_chunks.insert( entry.asString() );
	}
}

void PTRImportWorker::saveImportedChunks() const
{
	// Seeded as an array so an empty set serialises as [] rather than null.
	Json::Value root { Json::arrayValue };
	for ( const auto& chunk : m_imported_chunks ) root.append( chunk );

	QSaveFile file( QString::fromStdString( m_checkpoint.string() ) );
	const auto data = QByteArray::fromStdString( Json::writeString( Json::StreamWriterBuilder {}, root ) );
	if ( !file.open( QIODevice::WriteOnly ) || file.write( data ) != data.size() || !file.commit() )
		throw std::runtime_error( "Could not save PTR import progress" );
}

// The create endpoints resolve arrays in bulk. Keep mutation batches smaller
// because each set can contain many tags and requires separate server work.
static constexpr std::size_t CREATE_BATCH_SIZE { 512 };

struct PTRImportWorker::StepTags
{
	explicit StepTags( const std::vector< TagID >& ids ) : resolved( ids ), seen( ids.size() ) {}

	void add( std::uint32_t id )
	{
		if ( id >= resolved.size() ) throw std::runtime_error( "Unknown PTR tag ID in compact file" );
		if ( seen[ id ] ) return;
		seen[ id ] = true;
		if ( resolved[ id ] == TagID( 0 ) )
			missing.push_back( id );
		else
			++reused;
	}

	const std::vector< TagID >& resolved;
	std::vector< bool > seen;
	std::vector< std::uint32_t > missing;
	int reused {};
};

void PTRImportWorker::resolveStepTags(
	const DefinitionReader& dictionary,
	StepTags& tags,
	bool lookup_only,
	const QString& prefix,
	ContentStats& stats )
{
	auto& missing = tags.missing;
	// Read nearby index slots and tag strings together, regardless of record order.
	std::ranges::sort( missing );
	const auto total = tags.reused + static_cast< int >( missing.size() );
	stats.tag_count += total;
	TagRequestStats tag_stats;
	tag_stats.cached = tags.reused;
	int resolved = tags.reused;
	const auto report = [ & ]( std::size_t, std::size_t )
	{
		emit tagProgress(
			resolved,
			total,
			prefix + ( lookup_only ? tr( " · Looking up tags" ) : tr( " · Resolving tags" ) ),
			tag_stats.requests,
			tag_stats.submitted,
			tag_stats.cached,
			tag_stats.last_size );
	};
	if ( missing.empty() ) report( 0, 0 );
	runBatches< CREATE_BATCH_SIZE >(
		missing.size(),
		m_cancelled,
		[ & ]( std::size_t start, std::size_t end )
		{
			std::vector< std::pair< std::string, std::string > > batch;
			batch.reserve( end - start );
			for ( auto i = start; i < end; ++i )
			{
				const auto text = dictionary.tag( missing[ i ] );
				if ( !text ) throw std::runtime_error( "Unknown PTR tag ID in compact file" );
				batch.push_back( splitTag( *text ) );
			}
			return resolveTags( IDHANClient::instance(), batch, &tag_stats, lookup_only );
		},
		report,
		[ & ]( std::size_t i, TagID id )
		{
			m_ptr_tag_to_idhan[ missing[ i ] ] = id;
			++resolved;
		},
		lookup_only );
	stats.tags_reused += static_cast< int >( tag_stats.cached );
}

TagID PTRImportWorker::resolvedTag( const std::uint32_t ptr_id ) const
{
	if ( ptr_id >= m_ptr_tag_to_idhan.size() || m_ptr_tag_to_idhan[ ptr_id ] == TagID( 0 ) )
		throw std::runtime_error( "Unknown PTR tag ID in compact file" );
	return m_ptr_tag_to_idhan[ ptr_id ];
}

void PTRImportWorker::importChunk(
	const DefinitionReader& dictionary,
	const Chunk& chunk,
	bool remove,
	const TagDomainID domain_id,
	const QString& progress_prefix,
	ContentStats& stats )
{
	const auto indices = remove ? &ChunkRecord::del_tag_ids : &ChunkRecord::add_tag_ids;
	std::vector< std::size_t > rows;
	rows.reserve( chunk.records.size() );
	for ( std::size_t i = 0; i < chunk.records.size(); ++i )
		if ( !( chunk.records[ i ].*indices ).empty() ) rows.push_back( i );
	if ( rows.empty() ) return;

	// Encode only the current request, avoiding a second copy of every hash.
	std::vector< RecordID > record_ids( chunk.records.size(), RecordID( 0 ) );

	{
		runBatches< CREATE_BATCH_SIZE >(
			rows.size(),
			m_cancelled,
			[ & ]( const std::size_t s, const std::size_t e )
			{
				std::vector< std::string > hashes;
				hashes.reserve( e - s );
				for ( auto i = s; i < e; ++i ) hashes.push_back( toHex( chunk.records[ rows[ i ] ].sha256 ) );
				if ( remove && !m_stored_files_only ) return IDHANClient::instance().lookupRecords( hashes );
				return resolveMappingRecords( hashes );
			},
			[ & ]( const std::size_t done, const std::size_t total )
			{
				emit subProgress(
					static_cast< int >( done ),
					static_cast< int >( total ),
					progress_prefix + " · Resolving records",
					m_stored_files_only ? "/records/stored" : ( remove ? "/records/lookup" : "/records/create" ) );
			},
			[ & ]( const std::size_t i, const RecordID record_id )
			{
				const auto row = rows[ i ];
				record_ids[ row ] = record_id;
				// Count records with both operations only once.
				if ( record_id && ( !remove || chunk.records[ row ].add_tag_ids.empty() ) ) ++stats.records_created;
			},
			remove || m_stored_files_only );
	}

	if ( m_cancelled ) return;

	std::erase_if( rows, [ & ]( auto row ) { return record_ids[ row ] == 0; } );
	{
		StepTags tags( m_ptr_tag_to_idhan );
		for ( const auto row : rows )
			for ( const auto id : chunk.records[ row ].*indices ) tags.add( id );
		resolveStepTags( dictionary, tags, remove, progress_prefix, stats );
	}
	if ( m_cancelled ) return;

	// A lookup miss is a no-op. Leave its slot unresolved for a possible later addition.
	if ( remove )
		std::erase_if(
			rows,
			[ & ]( auto row )
			{
				return std::ranges::none_of(
					chunk.records[ row ].del_tag_ids, [ & ]( auto id ) { return m_ptr_tag_to_idhan[ id ] != 0; } );
			} );

	auto& count = remove ? stats.mappings_removed : stats.mappings_added;
	const auto label = progress_prefix + ( remove ? " · Removing mappings" : " · Adding mappings" );
	runBatches(
		rows.size(),
		m_cancelled,
		[ & ]( std::size_t start, std::size_t end )
		{
			std::vector< RecordID > records;
			std::vector< std::vector< TagID > > sets;
			records.reserve( end - start );
			sets.reserve( end - start );
			for ( auto pos = start; pos < end; ++pos )
			{
				const auto row = rows[ pos ];
				records.push_back( record_ids[ row ] );
				const auto& source = chunk.records[ row ].*indices;
				auto& tags = sets.emplace_back();
				tags.reserve( source.size() );
				for ( const auto index : source )
				{
					if ( remove && !m_ptr_tag_to_idhan[ index ] ) continue;
					tags.push_back( resolvedTag( index ) );
				}
				count += static_cast< int >( tags.size() );
			}

			auto& client = IDHANClient::instance();
			if ( remove ) return client.removeTags( std::move( records ), domain_id, std::move( sets ) );
			return client.addTags( std::move( records ), domain_id, std::move( sets ) );
		},
		[ & ]( auto current, auto total )
		{
			emit subProgress(
				static_cast< int >( current ),
				static_cast< int >( total ),
				label,
				remove ? "/records/tags/remove" : "/records/tags/add" );
		} );
}

bool PTRImportWorker::processCompacted( const TagDomainID domain_id )
{
	// Generation-qualified entry names distinguish repeated flattens. Include
	// the manifest digest for older compact directories with flat filenames.
	QCryptographicHash key( QCryptographicHash::Sha256 );
	key.addData( IDHANClient::instance().getBaseUrl().toEncoded() );
	key.addData( QByteArrayLiteral( "/" ) );
	key.addData( QByteArray::number( domain_id ) );
	key.addData( m_manifest_digest );
	if ( m_stored_files_only ) key.addData( QByteArrayLiteral( "/stored" ) );
	m_checkpoint = m_ptr_directory / ( "imported-" + key.result().toHex().toStdString() + ".json" );
	loadImportedChunks();
	const auto& file = m_manifest.relations_file;
	// Resume partial runs as before. A repeat import can repair stale relationships without
	// replaying additions or reimporting completed mapping chunks.
	const auto imported = [ & ]( const auto& chunk ) { return m_imported_chunks.contains( chunk.file ); };
	const bool complete = ( file.empty() || m_imported_chunks.contains( file ) )
	                   && std::ranges::all_of( m_manifest.chunks, imported );
	// A stored-only rerun can be interrupted during mapping removals, before relationships.
	const std::string retry_key = "retry-removals:" + file;
	const bool retry_removals = !file.empty() && ( complete || m_imported_chunks.contains( retry_key ) );
	if ( complete && m_stored_files_only )
	{
		m_imported_chunks.clear();
		if ( retry_removals ) m_imported_chunks.insert( retry_key );
	}
	const bool relationships_done = !file.empty() && !retry_removals && m_imported_chunks.contains( file );
	const bool remove_mappings = !m_manifest.discard_terminal_deletes && m_manifest.stats.terminal_deletes != 0;
	const auto removalKey = []( const ChunkEntry& entry ) { return "removed:" + entry.file; };
	const auto removed = [ & ]( const ChunkEntry& entry )
	{ return imported( entry ) || m_imported_chunks.contains( removalKey( entry ) ); };
	const auto steps = m_manifest.chunks.size() * ( remove_mappings ? 2 : 1 );
	const auto total = static_cast< int >( steps + !file.empty() );
	int completed = static_cast< int >( std::ranges::count_if( m_manifest.chunks, imported ) ) + relationships_done;
	if ( remove_mappings ) completed += static_cast< int >( std::ranges::count_if( m_manifest.chunks, removed ) );
	emit compactPlan( static_cast< int >( m_manifest.chunks.size() ), !file.empty(), completed, relationships_done );
	emit fileProcessed( completed, total );
	if ( completed == total ) return false;
	if ( m_cancelled ) return true;

	QTemporaryDir temporary( QString::fromStdString( ( m_ptr_directory / ".tag-index-XXXXXX" ).string() ) );
	if ( !temporary.isValid() ) throw std::runtime_error( temporary.errorString().toStdString() );
	const auto directory = QDir( temporary.path() ).filesystemPath();
	{
		DefinitionWriter writer( directory );
		const auto count = m_manifest.stats.used_tags;
		emit indexProgress( 0, static_cast< int >( count ) );
		indexTagDictionary(
			m_ptr_directory / m_manifest.tags_file,
			count,
			writer,
			[ & ]( std::size_t indexed )
			{
				emit indexProgress( static_cast< int >( indexed ), static_cast< int >( count ) );
				return !m_cancelled;
			} );
	}
	if ( m_cancelled ) return true;

	const DefinitionReader dictionary( directory );
	if ( dictionary.definedTagCount() != m_manifest.stats.used_tags )
		throw std::runtime_error( "Incomplete PTR dictionary index" );
	m_ptr_tag_to_idhan.assign( dictionary.tagIdCapacity(), TagID( 0 ) );

	PTRHistoryEntry index_entry {};
	index_entry.step = ImportStep::Dictionary;
	index_entry.file_count = 1;
	index_entry.stats.tag_count = static_cast< int >( dictionary.definedTagCount() );
	emit updateCompleted( index_entry );

	// Keep memory bounded to one chunk while completing every deletion before additions.
	const auto importMappings = [ & ]( bool remove )
	{
		int number = 0;
		for ( const auto& entry : m_manifest.chunks )
		{
			if ( m_cancelled ) return;
			++number;
			if ( remove ? removed( entry ) : imported( entry ) ) continue;

			const auto prefix = ( remove ? tr( "Chunk %1 · Deletions" ) : tr( "Chunk %1 · Additions" ) ).arg( number );
			emit progress( prefix + tr( " · Reading records" ) );
			const auto chunk = readChunk( m_ptr_directory / entry.file );
			if ( chunk.records.size() != entry.records )
				throw std::runtime_error( "Chunk record count differs from manifest" );

			PTRHistoryEntry history {};
			history.step = remove ? ImportStep::ChunkRemovals : ImportStep::Chunk;
			history.update_index = number;
			history.file_count = 1;
			importChunk( dictionary, chunk, remove, domain_id, prefix, history.stats );
			if ( m_cancelled ) return;

			if ( remove )
				m_imported_chunks.insert( removalKey( entry ) );
			else
			{
				m_imported_chunks.erase( removalKey( entry ) );
				m_imported_chunks.insert( entry.file );
			}
			saveImportedChunks();
			emit updateCompleted( history );
			emit fileProcessed( ++completed, total );
		}
	};
	if ( remove_mappings ) importMappings( true );
	if ( m_cancelled ) return true;

	if ( !file.empty() && !relationships_done )
	{
		if ( m_cancelled ) return true;
		emit relationshipsStarted();
		emit progress( "Reading parents and aliases" );
		PTRHistoryEntry history {};
		history.step = ImportStep::Relationships;
		history.file_count = 1;
		auto relations = readRelationsFile( m_ptr_directory / file );
		if ( retry_removals )
		{
			const auto added = []( const auto& record ) { return record.op == EventOp::Add; };
			std::erase_if( relations.parents, added );
			std::erase_if( relations.siblings, added );
		}
		const auto apply = [ & ]( const auto& records, RelationKind kind, EventOp op )
		{
			std::vector< TagPair > pairs;
			for ( const auto& record : records )
			{
				if ( m_cancelled ) return;
				if ( record.op != op ) continue;

				if ( op == EventOp::Delete && ( !m_ptr_tag_to_idhan[ record.a ] || !m_ptr_tag_to_idhan[ record.b ] ) )
					continue;
				pairs.emplace_back( resolvedTag( record.a ), resolvedTag( record.b ) );
			}
			applyRelationships( domain_id, kind, op, pairs, history.stats );
		};

		// Finish both kinds of deletion before any new edge can trigger cycle validation.
		for ( const auto op : { EventOp::Delete, EventOp::Add } )
		{
			StepTags tags( m_ptr_tag_to_idhan );
			for ( const auto* pairs : { &relations.parents, &relations.siblings } )
				for ( const auto& pair : *pairs )
				{
					if ( pair.op != op ) continue;
					tags.add( pair.a );
					tags.add( pair.b );
				}
			if ( tags.missing.empty() && !tags.reused ) continue;
			resolveStepTags( dictionary, tags, op == EventOp::Delete, tr( "Relationships" ), history.stats );
			if ( m_cancelled ) return true;

			apply( relations.parents, RelationKind::Parent, op );
			apply( relations.siblings, RelationKind::Alias, op );
		}
		if ( m_cancelled ) return true;
		m_relationship_summary =
			tr( "Removal requests covered %1 parent pairs and %2 alias pairs." )
				.arg(
					QLocale().toString( history.stats.parents_removed ),
					QLocale().toString( history.stats.aliases_removed ) );
		spdlog::info( "{}", m_relationship_summary.toStdString() );
		m_imported_chunks.erase( retry_key );
		m_imported_chunks.insert( file );
		saveImportedChunks();
		emit updateCompleted( history );
		emit fileProcessed( ++completed, total );
	}

	importMappings( false );
	if ( m_cancelled ) return true;

	spdlog::info( "Compacted import complete: {} steps", total );
	return false;
}

} // namespace idhan::hydrus::ptr
