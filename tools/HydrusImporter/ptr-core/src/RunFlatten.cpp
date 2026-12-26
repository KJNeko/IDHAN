#include "ptr/flatten/RunFlatten.hpp"

#include <json/json.h>
#include <spdlog/spdlog.h>

#include <format>
#include <fstream>
#include <random>
#include <regex>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ptr/flatten/DefinitionStore.hpp"
#include "ptr/flatten/FlattenScan.hpp"
#include "ptr/flatten/RelationsFile.hpp"

namespace idhan::hydrus::ptr
{

//! Removes the scratch directory, logging rather than throwing: failing to clean up must not
//! turn a successful flatten into a failed one.
void removeWorkDirectory( const std::filesystem::path& work_dir )
{
	std::error_code ec;
	std::filesystem::remove_all( work_dir, ec );
	if ( ec ) spdlog::warn( "Failed to remove the flatten work directory {}: {}", work_dir.string(), ec.message() );
}

//! Only remove files owned by the compact format. Never follow a generation symlink.
static void retirePreviousRuns( const std::filesystem::path& output, const std::string& current )
{
	namespace fs = std::filesystem;
	static const std::regex generation { "generation-[0-9a-f]{16}" };
	static const std::regex checkpoint { R"(imported-[0-9a-f]{64}\.json)" };
	static const std::regex chunk { R"(chunk-[0-9]{5,}\.idhanptr)" };

	for ( const auto& entry : fs::directory_iterator( output ) )
	{
		const auto name = entry.path().filename().string();
		if ( name == current || entry.is_symlink() ) continue;
		if ( entry.is_regular_file() && std::regex_match( name, checkpoint ) )
		{
			fs::remove( entry.path() );
			continue;
		}
		if ( !entry.is_directory() || !std::regex_match( name, generation ) ) continue;

		for ( const auto& file : fs::directory_iterator( entry ) )
		{
			if ( file.is_symlink() || !file.is_regular_file() ) continue;
			const auto filename = file.path().filename().string();
			if ( filename == TAGS_FILENAME || filename == RELATIONS_FILENAME || std::regex_match( filename, chunk ) )
				fs::remove( file.path() );
		}
		if ( fs::is_empty( entry ) ) fs::remove( entry );
	}
}

//! Switch the manifest before retiring any files from the previous generation.
static void publish(
	const std::filesystem::path& work,
	const std::filesystem::path& output,
	const std::string& generation,
	CompactManifest& manifest )
{
	const auto prefix = generation + "/";
	manifest.tags_file = prefix + manifest.tags_file;
	for ( auto& chunk : manifest.chunks ) chunk.file = prefix + chunk.file;
	if ( !manifest.relations_file.empty() ) manifest.relations_file = prefix + manifest.relations_file;
	writeManifest( work, manifest );
	std::filesystem::rename( work / OUTPUT_STAGING_SUBDIRECTORY, output / generation );
	try
	{
		std::filesystem::rename( work / MANIFEST_FILENAME, output / MANIFEST_FILENAME );
	}
	catch ( ... )
	{
		removeWorkDirectory( output / generation );
		throw;
	}
}

MetadataUpdate loadCorpusMetadata( const std::filesystem::path& dir )
{
	const auto cache_path = dir / "ptr_metadata.json";
	{
		std::ifstream file { cache_path };
		if ( file )
		{
			Json::Value root;
			Json::CharReaderBuilder builder;
			std::string errors;
			if ( Json::parseFromStream( builder, file, &root, &errors ) )
			{
				auto metadata = parseMetadataCacheJson( root );
				if ( !metadata.updates.empty() )
				{
					spdlog::info(
						"Loaded metadata from {}: {} update indices", cache_path.string(), metadata.updates.size() );
					return metadata;
				}
			}
			spdlog::warn( "Failed to parse {}: {}", cache_path.string(), errors );
		}
	}

	const auto raw_path = dir / "metadata.ptrupdate";
	if ( std::filesystem::exists( raw_path ) )
	{
		try
		{
			auto parsed = parseUpdateFile( raw_path );
			if ( auto* const metadata = std::get_if< MetadataUpdate >( &parsed ) )
			{
				spdlog::info(
					"Loaded metadata from {}: {} update indices", raw_path.string(), metadata->updates.size() );
				return std::move( *metadata );
			}
			spdlog::warn( "{} did not parse as a MetadataUpdate", raw_path.string() );
		}
		catch ( const std::exception& e )
		{
			spdlog::warn( "Failed to parse {}: {}", raw_path.string(), e.what() );
		}
	}

	throw std::runtime_error(
		std::format( "No PTR metadata found in {}. Run the download step first.", dir.string() ) );
}

FlattenOutcome runFlatten(
	const std::filesystem::path& ptr_dir,
	const std::filesystem::path& out_dir,
	const FlattenCallbacks& callbacks,
	const FlattenOptions options )
{
	FlattenOutcome outcome {};

	std::filesystem::path work_dir;

	try
	{
		std::filesystem::create_directories( out_dir );

		// Fail before spending hours, not after filling the disk mid-spill.
		const auto space = std::filesystem::space( out_dir );
		if ( space.available < options.required_free_bytes )
		{
			outcome.message = std::format(
				"Not enough free space at {}: {} GiB available, {} GiB required",
				out_dir.string(),
				space.available / ( 1024ULL * 1024 * 1024 ),
				options.required_free_bytes / ( 1024ULL * 1024 * 1024 ) );
			spdlog::error( "{}", outcome.message );
			return outcome;
		}

		FlattenLiveStats live {};
		live.discard_terminal_deletes = options.discard_terminal_deletes;
		const auto announce = [ & ]( FlattenStage stage )
		{
			live.stage = stage;
			live.completed = live.total = 0;
			if ( callbacks.statsUpdated ) callbacks.statsUpdated( live );
		};
		const auto progress = [ & ]( std::size_t done, std::size_t total )
		{
			live.completed = done;
			live.total = total;
		};
		announce( FlattenStage::Metadata );
		const auto metadata = loadCorpusMetadata( ptr_dir );

		if ( metadata.updates.empty() ) throw std::runtime_error( "No PTR updates found" );
		std::random_device random;
		const auto generation = std::format( "generation-{:08x}{:08x}", random(), random() );
		const auto scratch = out_dir / ( std::string( WORK_SUBDIRECTORY ) + "-" + generation );
		if ( !std::filesystem::create_directory( scratch ) )
			throw std::runtime_error( "Cannot reserve flatten workspace" );
		work_dir = scratch;
		const auto staging_dir = work_dir / OUTPUT_STAGING_SUBDIRECTORY;

		announce( FlattenStage::Scan );
		ScanCallbacks scan_callbacks {};
		scan_callbacks.cancelled = callbacks.cancelled;
		scan_callbacks.progress = progress;
		scan_callbacks.statsUpdated =
			[ &callbacks, &live ]( const std::uint64_t events_scanned, const std::uint64_t skipped_files )
		{
			live.events_scanned = events_scanned;
			live.skipped_files = skipped_files;
			if ( callbacks.statsUpdated ) callbacks.statsUpdated( live );
		};

		auto scan = scanCorpus( ptr_dir, metadata, work_dir, scan_callbacks, options.scan_thread_count );

		if ( scan.cancelled )
		{
			outcome.cancelled = true;
			outcome.message = "Cancelled during scan";
			removeWorkDirectory( work_dir );
			return outcome;
		}

		if ( scan.skipped_files > 0 && scan.events_written == 0 && scan.parents.empty() && scan.siblings.empty() )
			throw std::runtime_error( "No usable PTR content found. Check the download before flattening." );
		announce( FlattenStage::Collapse );

		CollapseResult collapse {};
		RelationsFileStats relation_stats {};
		std::uint64_t defined_tags { 0 };
		std::uint64_t used_tags { 0 };

		{
			// Scoped so the mmap is released before the work directory is removed.
			const DefinitionReader definitions { work_dir };

			TagUsageSet usage { definitions.tagIdCapacity() };

			CollapseCallbacks collapse_callbacks {};
			collapse_callbacks.cancelled = callbacks.cancelled;
			collapse_callbacks.progress = progress;
			collapse_callbacks.statsUpdated = [ &callbacks, &live ]( const CollapseProgressStats& stats )
			{
				live.records_flattened = stats.records_flattened;
				live.chains_collapsed = stats.chains_collapsed;
				live.terminal_deletes = stats.terminal_deletes;
				live.terminal_delete_records = stats.terminal_delete_records;
				live.chunks_written = stats.chunks_written;
				live.skipped_missing_definitions = stats.skipped_missing_definitions;
				if ( callbacks.statsUpdated ) callbacks.statsUpdated( live );
			};

			collapse = collapseBuckets(
				work_dir,
				staging_dir,
				definitions,
				usage,
				collapse_callbacks,
				CollapseOptions {
					.max_records_per_chunk = options.max_records_per_chunk,
					.discard_terminal_deletes = options.discard_terminal_deletes,
					.thread_count = options.collapse_thread_count } );

			if ( collapse.cancelled || ( callbacks.cancelled && callbacks.cancelled() ) )
			{
				outcome.cancelled = true;
				outcome.message = "Cancelled during collapse";
				removeWorkDirectory( work_dir );
				return outcome;
			}

			announce( FlattenStage::Relations );

			const auto parents = collapseRelations( std::move( scan.parents ), RelationKind::Parent );
			const auto siblings = collapseRelations( std::move( scan.siblings ), RelationKind::Alias );

			const TagLookup lookup = [ &definitions ]( const std::uint32_t tag_id )
			{ return definitions.tag( tag_id ); };
			if ( !parents.empty() || !siblings.empty() )
			{
				relation_stats =
					writeRelationsFile( staging_dir / RELATIONS_FILENAME, parents, siblings, lookup, usage );
				outcome.manifest.relations_file = RELATIONS_FILENAME;
			}

			defined_tags = definitions.definedTagCount();
			used_tags = usage.count();
			outcome.manifest.tags_file = TAGS_FILENAME;
			if ( !writeTagDictionary( staging_dir / TAGS_FILENAME, usage, lookup, callbacks.cancelled ) )
			{
				outcome.cancelled = true;
				outcome.message = "Cancelled while writing tags";
				removeWorkDirectory( work_dir );
				return outcome;
			}
		}

		outcome.manifest.format_version = CHUNK_FORMAT_VERSION;
		outcome.manifest.first_update_index = scan.first_update_index;
		outcome.manifest.last_update_index = scan.last_update_index;
		outcome.manifest.max_records_per_chunk = options.max_records_per_chunk;
		outcome.manifest.discard_terminal_deletes = options.discard_terminal_deletes;
		outcome.manifest.chunks = std::move( collapse.chunks );
		outcome.manifest.stats = collapse.stats;
		outcome.manifest.stats.skipped_files = scan.skipped_files;
		outcome.manifest.stats.skipped_missing_definitions += relation_stats.missing_definitions;
		outcome.manifest.stats.defined_tags = defined_tags;
		outcome.manifest.stats.used_tags = used_tags;

		if ( callbacks.statsUpdated )
		{
			live.tags_counted = true;
			live.defined_tags = defined_tags;
			live.used_tags = used_tags;
			live.skipped_missing_definitions = outcome.manifest.stats.skipped_missing_definitions;
			callbacks.statsUpdated( live );
		}

		// Written last. Until this exists the directory is not a compacted directory.
		announce( FlattenStage::Publish );
		if ( callbacks.cancelled && callbacks.cancelled() )
		{
			outcome.cancelled = true;
			outcome.message = "Cancelled before publishing";
			removeWorkDirectory( work_dir );
			return outcome;
		}
		publish( work_dir, out_dir, generation, outcome.manifest );
		try
		{
			retirePreviousRuns( out_dir, generation );
		}
		catch ( const std::exception& e )
		{
			spdlog::warn( "Published {} but could not finish cleaning previous PTR runs: {}", generation, e.what() );
		}

		removeWorkDirectory( work_dir );

		outcome.success = true;
		outcome.message = std::format(
			"Flattened {} events into {} mappings across {} chunks. {} terminal deletes {} across {} records; "
			"{} of {} defined tags were unused",
			outcome.manifest.stats.events_scanned,
			outcome.manifest.stats.mappings_after_collapse,
			outcome.manifest.chunks.size(),
			outcome.manifest.stats.terminal_deletes,
			options.discard_terminal_deletes ? "discarded" : "kept",
			outcome.manifest.stats.terminal_delete_records,
			defined_tags - used_tags,
			defined_tags );

		spdlog::info( "{}", outcome.message );
	}
	catch ( const std::exception& e )
	{
		outcome.success = false;
		outcome.message = e.what();
		spdlog::error( "Flatten failed: {}", e.what() );
		if ( !work_dir.empty() ) removeWorkDirectory( work_dir );
	}

	return outcome;
}

} // namespace idhan::hydrus::ptr
