#include "ptr/flatten/FlattenScan.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <format>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "ptr/flatten/BucketSpill.hpp"
#include "ptr/flatten/DefinitionStore.hpp"
#include "ptr/flatten/ParallelFor.hpp"

namespace idhan::hydrus::ptr
{

unsigned defaultScanThreadCount()
{
	return defaultWorkerCount();
}

//! One update file to process: its hash (== filename) and the update it belongs to.
struct ScanWorkItem
{
	std::string hash_hex;
	std::uint16_t update_index;
};

void appendRelations(
	std::vector< RelationEvent >& out,
	const std::vector< std::pair< int, int > >& pairs,
	const std::uint16_t update_index,
	const EventOp op )
{
	for ( const auto& [ a, b ] : pairs )
	{
		out.push_back(
			RelationEvent {
				static_cast< std::uint32_t >( a ),
				static_cast< std::uint32_t >( b ),
				update_index,
				static_cast< std::uint8_t >( op ),
				0 } );
	}
}

//! Each scan lane reuses up to 3 MiB of event storage across files.
std::uint64_t spillMappings( BucketWriter& buckets, const ContentUpdate& content, std::uint16_t index )
{
	constexpr std::size_t capacity = 64;
	thread_local std::vector< std::vector< MappingEvent > > buffers( BUCKET_COUNT );
	std::vector< std::size_t > touched;
	std::uint64_t written = 0;
	const auto spill = [ & ]( const auto& mappings, EventOp op )
	{
		for ( const auto& mapping : mappings )
		{
			written += mapping.hash_ids.size();
			for ( const auto id : mapping.hash_ids )
			{
				const auto hash = static_cast< std::uint32_t >( id );
				const auto bucket = bucketFor( hash );
				auto& buffer = buffers[ bucket ];
				if ( buffer.empty() )
				{
					buffer.reserve( capacity );
					touched.push_back( bucket );
				}
				else if ( buffer.size() == capacity )
				{
					buckets.writeBatch( bucket, buffer );
					buffer.clear();
				}
				buffer.push_back(
					{ hash,
					  static_cast< std::uint32_t >( mapping.tag_id ),
					  index,
					  static_cast< std::uint8_t >( op ),
					  0 } );
			}
		}
	};
	spill( content.mappings_add, EventOp::Add );
	spill( content.mappings_delete, EventOp::Delete );
	for ( const auto bucket : touched )
	{
		buckets.writeBatch( bucket, buffers[ bucket ] );
		buffers[ bucket ].clear();
	}
	return written;
}

ScanResult scanCorpus(
	const std::filesystem::path& ptr_dir,
	const MetadataUpdate& metadata,
	const std::filesystem::path& work_dir,
	const ScanCallbacks& callbacks,
	const unsigned thread_count )
{
	ScanResult result {};

	auto updates = metadata.updates;
	std::ranges::sort( updates, []( const auto& a, const auto& b ) { return a.index < b.index; } );

	std::filesystem::create_directories( work_dir );

	if ( updates.empty() )
	{
		spdlog::warn( "Scan asked to process an empty metadata list" );
		return result;
	}

	for ( const auto& update : updates )
	{
		if ( update.index < 0 || update.index > static_cast< int >( MAX_UPDATE_INDEX ) )
			throw std::runtime_error(
				std::format(
					"Update\n"
					"    index {} is outside the range MappingEvent can represent (0.. {})",
					update.index,
					MAX_UPDATE_INDEX ) );
	}

	result.first_update_index = updates.front().index;
	result.last_update_index = updates.back().index;

	std::vector< ScanWorkItem > items;
	for ( const auto& update : updates )
		for ( const auto& hash_hex : update.hashes )
			items.push_back( { hash_hex, static_cast< std::uint16_t >( update.index ) } );

	const std::size_t total_files { items.size() };

	DefinitionWriter definitions { work_dir };
	BucketWriter buckets { work_dir };

	std::atomic< std::uint64_t > events_written { 0 };
	std::atomic< std::uint64_t > skipped_files { 0 };
	std::size_t files_done {};
	std::chrono::steady_clock::time_point next_report {};

	std::mutex merge_mutex;

	const auto body = [ & ]( const std::size_t index ) -> bool
	{
		{
			std::lock_guard< std::mutex > lock { merge_mutex };
			if ( callbacks.cancelled && callbacks.cancelled() ) return false;
		}

		const auto& item = items[ index ];
		const auto path = ptr_dir / ( item.hash_hex + ".ptrupdate" );

		const bool missing = !std::filesystem::exists( path );

		std::optional< ParsedUpdate > parsed;
		std::string parse_error;
		if ( !missing )
		{
			try
			{
				parsed = parseUpdateFile( path );
			}
			catch ( const std::exception& e )
			{
				parse_error = e.what();
			}
		}

		std::vector< RelationEvent > parents;
		std::vector< RelationEvent > siblings;

		if ( missing )
		{
			spdlog::warn(
				"Update\n"
				"    file missing,\n"
				"    skipping: {}",
				path.string() );
			skipped_files.fetch_add( 1, std::memory_order_relaxed );
		}
		else if ( !parse_error.empty() )
		{
			// One unreadable file must not end a multi-hour scan.
			spdlog::error( "Failed to scan {}: {}", item.hash_hex, parse_error );
			skipped_files.fetch_add( 1, std::memory_order_relaxed );
		}
		else if ( const auto* const defs = std::get_if< DefinitionsUpdate >( &*parsed ) )
		{
			definitions.writeUpdate( *defs );
		}
		else if ( const auto* const content = std::get_if< ContentUpdate >( &*parsed ) )
		{
			const auto spilled = spillMappings( buckets, *content, item.update_index );
			events_written.fetch_add( spilled, std::memory_order_relaxed );

			appendRelations( parents, content->tag_parents_add, item.update_index, EventOp::Add );
			appendRelations( parents, content->tag_parents_delete, item.update_index, EventOp::Delete );
			appendRelations( siblings, content->tag_siblings_add, item.update_index, EventOp::Add );
			appendRelations( siblings, content->tag_siblings_delete, item.update_index, EventOp::Delete );
		}

		std::lock_guard lock { merge_mutex };
		const auto done = ++files_done;
		result.parents.insert( result.parents.end(), parents.begin(), parents.end() );
		result.siblings.insert( result.siblings.end(), siblings.begin(), siblings.end() );

		const auto now = std::chrono::steady_clock::now();
		if ( done != total_files && now < next_report ) return true;
		next_report = now + std::chrono::milliseconds( 250 );
		if ( callbacks.progress ) callbacks.progress( done, total_files );
		if ( callbacks.statsUpdated )
			callbacks.statsUpdated(
				events_written.load( std::memory_order_relaxed ), skipped_files.load( std::memory_order_relaxed ) );

		return true;
	};

	result.cancelled = !parallelIndexed( total_files, thread_count, body );

	buckets.flush();

	result.events_written = events_written.load( std::memory_order_relaxed );
	result.skipped_files = skipped_files.load( std::memory_order_relaxed );
	result.rejected_hashes = definitions.rejectedHashes();

	spdlog::info(
		"Scan complete: {} events, {} files skipped, {} hashes rejected, {} parent and {} sibling events",
		result.events_written,
		result.skipped_files,
		result.rejected_hashes,
		result.parents.size(),
		result.siblings.size() );

	return result;
}

} // namespace idhan::hydrus::ptr
