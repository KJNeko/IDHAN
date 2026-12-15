#include "ptr/flatten/FlattenCollapse.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <mutex>
#include <numeric>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "ptr/flatten/BucketSpill.hpp"
#include "ptr/flatten/ChunkFormat.hpp"
#include "ptr/flatten/ParallelFor.hpp"

namespace idhan::hydrus::ptr
{

unsigned defaultCollapseThreadCount()
{
	return defaultWorkerCount();
}

//! Everything one bucket's collapse produced, computed with no shared state touched.
struct BucketCollapseResult
{
	RecordBatch batch {};
	std::uint64_t events_scanned { 0 };
	std::uint64_t mappings_after_collapse { 0 };
	std::uint64_t terminal_deletes { 0 };
	std::uint64_t terminal_delete_records { 0 };
	std::uint64_t missing_hashes {};
};

//! Reads, sorts, and walks one bucket's events into whole records. Safe to run concurrently for
//! different buckets.
BucketCollapseResult collapseOneBucket(
	const std::filesystem::path& work_dir,
	const std::size_t bucket,
	const DefinitionReader& definitions,
	const bool discard_terminal_deletes )
{
	BucketCollapseResult out {};

	auto events = readBucket( bucketPath( work_dir, bucket ) );
	if ( events.empty() ) return out;

	out.events_scanned = events.size();

	std::ranges::sort( events, eventLess );

	std::vector< std::uint32_t > dels;
	std::size_t record_start { 0 };
	while ( record_start < events.size() )
	{
		const auto hash_id = events[ record_start ].hash_id;

		std::size_t record_end { record_start };
		while ( record_end < events.size() && events[ record_end ].hash_id == hash_id ) ++record_end;

		const auto sha = definitions.hash( hash_id );
		if ( !sha.has_value() )
		{
			++out.missing_hashes;
			record_start = record_end;
			continue;
		}

		const auto start = out.batch.ids.size();
		dels.clear();

		const auto deletes_before = out.terminal_deletes;

		std::size_t chain_start { record_start };
		while ( chain_start < record_end )
		{
			const auto tag_id = events[ chain_start ].tag_id;

			std::size_t chain_end { chain_start };
			while ( chain_end < record_end && events[ chain_end ].tag_id == tag_id ) ++chain_end;

			// Only the final operation is serialized. eventLess breaks ties in favor of deletes.
			if ( events[ chain_end - 1 ].op == static_cast< std::uint8_t >( EventOp::Add ) )
			{
				out.batch.ids.push_back( tag_id );
				++out.mappings_after_collapse;
			}
			else
			{
				++out.terminal_deletes;

				if ( !discard_terminal_deletes )
				{
					dels.push_back( tag_id );
					++out.mappings_after_collapse;
				}
			}

			chain_start = chain_end;
		}

		if ( out.terminal_deletes > deletes_before ) ++out.terminal_delete_records;

		// A discarded removal must not cause the importer to create an empty record.
		if ( out.batch.ids.size() == start && dels.empty() )
		{
			record_start = record_end;
			continue;
		}

		std::array< std::byte, SHA256_BYTES > sha_bytes {};
		std::ranges::copy( *sha, sha_bytes.begin() );

		out.batch.records.push_back(
			{ sha_bytes,
			  static_cast< std::uint32_t >( out.batch.ids.size() - start ),
			  static_cast< std::uint32_t >( dels.size() ) } );
		out.batch.ids.append_range( dels );

		record_start = record_end;
	}

	return out;
}

//! Collects collapsed records from every worker and writes them out in chunks of \p cap.
//! Thread-safe; sealing a batch runs with the lock released, so several workers can seal at once.
class ChunkSink
{
  public:

	ChunkSink(
		std::filesystem::path out_dir,
		const CollapseOptions& options,
		const TagLookup& lookup,
		TagUsageSet& usage ) :
	  m_out_dir( std::move( out_dir ) ),
	  m_cap( std::max< std::size_t >( options.max_records_per_chunk, 1 ) ),
	  m_lookup( lookup ),
	  m_usage( usage )
	{}

	ChunkSink( const ChunkSink& ) = delete;
	ChunkSink& operator=( const ChunkSink& ) = delete;
	ChunkSink( ChunkSink&& ) = delete;
	ChunkSink& operator=( ChunkSink&& ) = delete;

	~ChunkSink() = default;

	//! Transfer whole runs under the lock. Compression happens outside it.
	void add( const RecordBatch& input )
	{
		auto records = std::span { input.records };
		auto ids = std::span { input.ids };
		while ( !records.empty() )
		{
			std::unique_lock lock { m_mutex };
			const auto run = records.first( std::min( m_cap - m_pending.records.size(), records.size() ) );
			std::size_t count {};
			for ( const auto& record : run ) count += record.adds + record.dels;
			m_pending.records.append_range( run );
			m_pending.ids.append_range( ids.first( count ) );
			records = records.subspan( run.size() );
			ids = ids.subspan( count );
			if ( m_pending.records.size() == m_cap )
			{
				auto batch = takeBatch();
				lock.unlock();
				seal( std::move( batch ) );
			}
		}
	}

	//! Writes whatever is left over. Call once, after every worker has finished.
	void close()
	{
		std::unique_lock< std::mutex > lock { m_mutex };
		if ( m_pending.records.empty() ) return;

		auto batch = takeBatch();
		lock.unlock();
		seal( std::move( batch ) );
	}

	//! Chunks sealed and tag definitions missed so far. Safe to call while workers are adding.
	std::pair< std::uint64_t, std::uint64_t > totals() const
	{
		std::lock_guard< std::mutex > lock { m_mutex };
		return { m_entries.size(), m_missing_definitions };
	}

	//! Only safe once every worker has finished and close() has run.
	std::vector< ChunkEntry >& entries() noexcept { return m_entries; }

  private:

	//! One chunk's worth of records, claimed by the caller along with the name it will be written
	//! under. \pre The caller holds m_mutex.
	struct Batch
	{
		std::string name;
		RecordBatch data;
	};

	Batch takeBatch()
	{
		Batch batch { std::format( "chunk-{:05}.idhanptr", m_next_index++ ), std::move( m_pending ) };
		m_pending = {};

		return batch;
	}

	//! \pre The caller holds no lock. Nothing else can reach \p batch.
	void seal( Batch batch )
	{
		const auto stats = writeChunk( m_out_dir / batch.name, batch.data, m_lookup, m_usage );
		const auto records = stats.records;
		std::lock_guard< std::mutex > lock { m_mutex };
		if ( records != 0 ) m_entries.push_back( ChunkEntry { std::move( batch.name ), records, stats.mappings } );
		m_missing_definitions += stats.missing_definitions;
	}

	std::filesystem::path m_out_dir;
	std::size_t m_cap;
	const TagLookup& m_lookup;
	TagUsageSet& m_usage;

	mutable std::mutex m_mutex {};
	RecordBatch m_pending {};
	std::size_t m_next_index { 0 };
	std::vector< ChunkEntry > m_entries {};
	std::uint64_t m_missing_definitions { 0 };
};

CollapseResult collapseBuckets(
	const std::filesystem::path& work_dir,
	const std::filesystem::path& out_dir,
	const DefinitionReader& definitions,
	TagUsageSet& usage,
	const CollapseCallbacks& callbacks,
	const CollapseOptions options )
{
	CollapseResult result {};

	std::filesystem::create_directories( out_dir );

	const TagLookup lookup = [ &definitions ]( const std::uint32_t tag_id ) { return definitions.tag( tag_id ); };

	ChunkSink sink { out_dir, options, lookup, usage };

	std::uint64_t records_flattened { 0 };
	std::uint64_t events_scanned { 0 };
	std::uint64_t mappings_after_collapse { 0 };
	std::uint64_t terminal_deletes { 0 };
	std::uint64_t terminal_delete_records { 0 };
	std::uint64_t missing_hashes {};
	std::size_t buckets_done {};
	std::chrono::steady_clock::time_point next_report {};

	std::mutex callback_mutex;

	const auto body = [ & ]( const std::size_t bucket ) -> bool
	{
		{
			std::lock_guard< std::mutex > lock { callback_mutex };
			if ( callbacks.cancelled && callbacks.cancelled() ) return false;
		}

		auto collapsed = collapseOneBucket( work_dir, bucket, definitions, options.discard_terminal_deletes );

		if ( !collapsed.batch.records.empty() ) sink.add( collapsed.batch );

		std::lock_guard lock { callback_mutex };
		events_scanned += collapsed.events_scanned;
		mappings_after_collapse += collapsed.mappings_after_collapse;
		terminal_deletes += collapsed.terminal_deletes;
		terminal_delete_records += collapsed.terminal_delete_records;
		records_flattened += collapsed.batch.records.size();
		missing_hashes += collapsed.missing_hashes;

		const auto done = ++buckets_done;
		const auto now = std::chrono::steady_clock::now();
		if ( done != BUCKET_COUNT && now < next_report ) return true;
		next_report = now + std::chrono::milliseconds( 250 );
		if ( callbacks.progress ) callbacks.progress( done, BUCKET_COUNT );
		if ( callbacks.statsUpdated )
		{
			const auto [ chunks, missing ] = sink.totals();

			callbacks.statsUpdated(
				CollapseProgressStats {
					.records_flattened = records_flattened,
					.chains_collapsed = events_scanned - mappings_after_collapse,
					.terminal_deletes = terminal_deletes,
					.terminal_delete_records = terminal_delete_records,
					.chunks_written = chunks,
					.skipped_missing_definitions = missing + missing_hashes } );
		}

		return true;
	};

	result.cancelled = !parallelIndexed( BUCKET_COUNT, options.thread_count, body );

	if ( result.cancelled ) return result;
	sink.close();

	result.stats.skipped_missing_definitions = sink.totals().second + missing_hashes;
	result.chunks = std::move( sink.entries() );

	std::ranges::sort( result.chunks, []( const auto& a, const auto& b ) { return a.file < b.file; } );

	records_flattened = 0;
	for ( const auto& chunk : result.chunks ) records_flattened += chunk.records;
	result.stats.events_scanned = events_scanned;
	result.stats.mappings_after_collapse = std::accumulate(
		result.chunks.begin(),
		result.chunks.end(),
		std::uint64_t {},
		[]( auto total, const auto& chunk ) { return total + chunk.mappings; } );
	result.stats.terminal_deletes = terminal_deletes;
	result.stats.terminal_delete_records = terminal_delete_records;
	result.stats.events_collapsed = result.stats.events_scanned - result.stats.mappings_after_collapse;

	if ( callbacks.statsUpdated )
		callbacks.statsUpdated(
			CollapseProgressStats {
				.records_flattened = records_flattened,
				.chains_collapsed = result.stats.events_collapsed,
				.terminal_deletes = result.stats.terminal_deletes,
				.terminal_delete_records = result.stats.terminal_delete_records,
				.chunks_written = result.chunks.size(),
				.skipped_missing_definitions = result.stats.skipped_missing_definitions } );

	spdlog::info(
		"Collapse complete: {} events scanned, {} mappings written ({} collapsed away), {} terminal deletes {} across "
		"{} records, {} chunks",
		result.stats.events_scanned,
		result.stats.mappings_after_collapse,
		result.stats.events_collapsed,
		result.stats.terminal_deletes,
		options.discard_terminal_deletes ? "discarded" : "kept",
		result.stats.terminal_delete_records,
		result.chunks.size() );

	return result;
}

} // namespace idhan::hydrus::ptr
