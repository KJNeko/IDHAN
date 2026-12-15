#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <random>
#include <thread>
#include <zlib.h>

#include "ptr/flatten/BucketSpill.hpp"
#include "ptr/flatten/DefinitionStore.hpp"
#include "ptr/flatten/RelationsFile.hpp"
#include "ptr/flatten/RunFlatten.hpp"

namespace idhan::hydrus::ptr::test
{

TEST_CASE( "Automatic PTR workers follow the system logical CPU count", "[ptr][flatten]" )
{
	const auto expected = std::max( 1u, std::thread::hardware_concurrency() );
	REQUIRE( defaultScanThreadCount() == expected );
	REQUIRE( defaultCollapseThreadCount() == expected );
}

struct StorageDirectory
{
	std::filesystem::path path {
		std::filesystem::temp_directory_path() / std::format( "idhan-ptr-{}", std::random_device {}() )
		/ std::filesystem::path( u8"定義" )
	};

	StorageDirectory() { std::filesystem::create_directories( path ); }

	~StorageDirectory()
	{
		std::error_code error;
		std::filesystem::remove_all( path.parent_path(), error );
	}
};

TEST_CASE( "PTR definitions preserve sparse offsets beyond 4 GiB", "[ptr][storage]" )
{
	StorageDirectory directory;
	constexpr std::uint32_t high_id { ( 1U << 27 ) + 7 };
	const std::string hash( 64, 'a' );
	{
		DefinitionWriter writer { directory.path };
		REQUIRE( writer.writeHash( high_id, hash ) );
		writer.writeTag( 5, "series:example" );
	}

	REQUIRE(
		std::filesystem::file_size( directory.path / HASHES_FILENAME )
	    == ( static_cast< std::uint64_t >( high_id ) + 1 ) * SHA256_BYTES );
	DefinitionReader reader { directory.path };
	const auto value = reader.hash( high_id );
	REQUIRE( value.has_value() );
	REQUIRE( std::ranges::all_of( value.value(), []( const std::byte byte ) { return byte == std::byte { 0xaa }; } ) );
	REQUIRE_FALSE( reader.hash( high_id - 1 ).has_value() );
	REQUIRE_FALSE( reader.hash( high_id + 1 ).has_value() );
	REQUIRE( reader.tag( 5 ) == "series:example" );
	REQUIRE_FALSE( reader.tag( 4 ).has_value() );
	REQUIRE( reader.definedTagCount() == 1 );
}

inline constexpr std::uint32_t DEFINITIONS_PER_THREAD { 48 };

void writeDefinitions( DefinitionWriter& writer, const std::uint32_t thread )
{
	for ( std::uint32_t index {}; index < DEFINITIONS_PER_THREAD; ++index )
	{
		const auto id = thread * DEFINITIONS_PER_THREAD + index;
		writer.writeHash( id, std::format( "{:064x}", id + 1 ) );
		writer.writeTag( id, std::format( "tag:{}", id ) );
	}
}

TEST_CASE( "Concurrent PTR definition writes keep independent offsets", "[ptr][storage]" )
{
	StorageDirectory directory;
	constexpr std::uint32_t threads { 8 };
	{
		DefinitionWriter writer { directory.path };
		std::vector< std::jthread > workers;
		for ( std::uint32_t thread {}; thread < threads; ++thread )
			workers.emplace_back( writeDefinitions, std::ref( writer ), thread );
	}

	DefinitionReader reader { directory.path };
	REQUIRE( reader.definedTagCount() == threads * DEFINITIONS_PER_THREAD );
	for ( std::uint32_t id {}; id < threads * DEFINITIONS_PER_THREAD; ++id )
	{
		INFO( "definition id: " << id );
		const auto hash = reader.hash( id );
		REQUIRE( hash.has_value() );
		const auto expected = decodeSha256Hex( std::format( "{:064x}", id + 1 ) );
		REQUIRE( expected.has_value() );
		REQUIRE( std::ranges::equal( hash.value(), expected.value() ) );
		REQUIRE( reader.tag( id ) == std::format( "tag:{}", id ) );
	}
}

TEST_CASE( "PTR buckets round trip binary records in Unicode directories", "[ptr][storage]" )
{
	StorageDirectory directory;
	constexpr MappingEvent event { 10, 26, 13, static_cast< std::uint8_t >( EventOp::Add ), 0 };
	{
		BucketWriter writer { directory.path, 1 };
		writer.write( event );
		writer.write( event );
	}

	const auto events = readBucket( bucketPath( directory.path, bucketFor( event.hash_id ) ) );
	REQUIRE( events.size() == 2 );
	for ( const auto& stored : events )
	{
		REQUIRE( stored.hash_id == event.hash_id );
		REQUIRE( stored.tag_id == event.tag_id );
		REQUIRE( stored.update_index == event.update_index );
		REQUIRE( stored.op == event.op );
	}
}

static void writeUpdate( const std::filesystem::path& path, const std::string& json )
{
	uLongf length = compressBound( json.size() );
	std::vector< Bytef > data( length );
	REQUIRE( compress( data.data(), &length, reinterpret_cast< const Bytef* >( json.data() ), json.size() ) == Z_OK );
	std::ofstream file( path, std::ios::binary );
	file.write( reinterpret_cast< const char* >( data.data() ), length );
	REQUIRE( file.good() );
}

TEST_CASE( "PTR flatten publishes complete independent generations", "[ptr][flatten]" )
{
	StorageDirectory dir;
	const auto out = dir.path / "compact";
	std::ofstream( dir.path / "ptr_metadata.json" )
	    << R"({"updates":[{"index":1,"hashes":["defs","adds"]},{"index":2,"hashes":["changes"]}]})";
	writeUpdate(
		dir.path / "defs.ptrupdate",
		R"([36,1,[[0,[[1,")" + std::string( 64, 'a' ) + R"("],[4097,")" + std::string( 64, 'b' )
	        + R"("]]],[1,[[2,"a"],[3,"b"],[6,"c"]]]]])" );
	writeUpdate(
		dir.path / "adds.ptrupdate",
		R"([34,1,[[0,[[0,[[2,[1,4097]],[3,[1]],[9,[1]]]]]],[2,[[0,[[2,3]]]]],[1,[[0,[[6,3]]]]]]])" );
	writeUpdate( dir.path / "changes.ptrupdate", R"([34,1,[[0,[[0,[[2,[1]]]],[1,[[2,[1]]]]]],[2,[[1,[[2,3]]]]]]])" );
	FlattenOptions options {
		.max_records_per_chunk = 1, .required_free_bytes = 0, .scan_thread_count = 3, .collapse_thread_count = 2
	};
	std::vector< FlattenStage > stages;
	FlattenCallbacks callbacks;
	callbacks.statsUpdated = [ & ]( const FlattenLiveStats& stats )
	{
		if ( stages.empty() || stages.back() != stats.stage ) stages.push_back( stats.stage );
	};
	options.discard_terminal_deletes = false;
	const auto first = runFlatten( dir.path, out, callbacks, options );
	REQUIRE(
		stages
	    == std::vector< FlattenStage > {
			FlattenStage::Metadata,
			FlattenStage::Scan,
			FlattenStage::Collapse,
			FlattenStage::Relations,
			FlattenStage::Publish } );
	INFO( first.message );
	REQUIRE( first.success );
	const auto manifest = readManifest( out );
	REQUIRE( manifest.stats.skipped_files == 0 );
	REQUIRE( manifest.stats.events_scanned == 6 );
	REQUIRE( manifest.stats.mappings_after_collapse == 3 );
	REQUIRE( manifest.stats.skipped_missing_definitions == 1 );
	REQUIRE( manifest.chunks.size() == 2 );
	const auto chunk = readChunk( out / manifest.chunks.front().file );
	REQUIRE( chunk.records.size() == 1 );
	REQUIRE( chunk.records.front().add_indices == std::vector< std::uint32_t > { 1 } );
	REQUIRE( chunk.records.front().del_indices == std::vector< std::uint32_t > { 0 } );
	const auto relations = readRelationsFile( out / manifest.relations_file );
	REQUIRE( relations.parents.size() == 1 );
	REQUIRE( relations.siblings.size() == 1 );
	REQUIRE( relations.parents.front().op == EventOp::Delete );
	REQUIRE( relations.strings.at( relations.siblings.front().a_index ).tag == "c" );
	REQUIRE( relations.strings.at( relations.siblings.front().b_index ).tag == "b" );

	FlattenCallbacks cancel;
	cancel.cancelled = [] { return true; };
	REQUIRE( runFlatten( dir.path, out, cancel, options ).cancelled );
	REQUIRE( readManifest( out ).relations_file == manifest.relations_file );

	bool publishing = false;
	cancel.statsUpdated = [ & ]( const FlattenLiveStats& stats ) { publishing = stats.stage == FlattenStage::Publish; };
	cancel.cancelled = [ & ] { return publishing; };
	REQUIRE( runFlatten( dir.path, out, cancel, options ).cancelled );
	REQUIRE( readManifest( out ).relations_file == manifest.relations_file );

	options.discard_terminal_deletes = true;

	const auto second = runFlatten( dir.path, out, {}, options );
	REQUIRE( second.success );
	REQUIRE( second.manifest.stats.mappings_after_collapse == 2 );
	REQUIRE( second.manifest.relations_file != manifest.relations_file );
	REQUIRE( readChunk( out / second.manifest.chunks.front().file ).records.front().del_indices.empty() );
	REQUIRE( readChunk( out / manifest.chunks.front().file ).records.front().del_indices.size() == 1 );
}

TEST_CASE( "Final removals survive only when requested and never leave empty records", "[ptr][flatten]" )
{
	StorageDirectory dir;
	const auto out = dir.path / "compact";
	std::ofstream( dir.path / "ptr_metadata.json" )
	    << R"({"updates":[{"index":1,"hashes":["defs","add"]},{"index":2,"hashes":["del"]}]})";
	writeUpdate(
		dir.path / "defs.ptrupdate", R"([36,1,[[0,[[1,")" + std::string( 64, 'a' ) + R"("]]],[1,[[2,"tag"]]]]])" );
	writeUpdate( dir.path / "add.ptrupdate", R"([34,1,[[0,[[0,[[2,[1]]]]]]]])" );
	writeUpdate( dir.path / "del.ptrupdate", R"([34,1,[[0,[[1,[[2,[1]]]]]]]])" );

	FlattenOptions options { .required_free_bytes = 0 };
	const auto fresh = runFlatten( dir.path, out, {}, options );
	REQUIRE( fresh.success );
	REQUIRE( fresh.manifest.discard_terminal_deletes );
	REQUIRE( fresh.manifest.chunks.empty() );
	REQUIRE( fresh.manifest.relations_file.empty() );
	REQUIRE( fresh.manifest.stats.terminal_deletes == 1 );
	REQUIRE( fresh.manifest.stats.events_collapsed == 2 );
	REQUIRE( fresh.manifest.stats.used_tags == 0 );

	options.discard_terminal_deletes = false;
	const auto keep = runFlatten( dir.path, out, {}, options );
	REQUIRE( keep.success );
	REQUIRE_FALSE( keep.manifest.discard_terminal_deletes );
	REQUIRE( keep.manifest.chunks.size() == 1 );
	REQUIRE( keep.manifest.stats.mappings_after_collapse == 1 );
	const auto chunk = readChunk( out / keep.manifest.chunks.front().file );
	REQUIRE( chunk.records.size() == 1 );
	REQUIRE( chunk.records.front().add_indices.empty() );
	REQUIRE( chunk.records.front().del_indices == std::vector< std::uint32_t > { 0 } );

	std::ofstream( dir.path / "ptr_metadata.json" )
	    << R"({"updates":[{"index":1,"hashes":["defs","add"]},{"index":2,"hashes":["del"]},{"index":3,"hashes":["add"]}]})";
	options.discard_terminal_deletes = true;
	const auto readded = runFlatten( dir.path, out, {}, options );
	REQUIRE( readded.success );
	REQUIRE( readded.manifest.stats.events_collapsed == 2 );
	const auto restored = readChunk( out / readded.manifest.chunks.at( 0 ).file );
	REQUIRE( restored.records.at( 0 ).del_indices.empty() );
	REQUIRE( restored.records.at( 0 ).add_indices == std::vector< std::uint32_t > { 0 } );
}

TEST_CASE( "Missing tag definitions do not produce empty chunks", "[ptr][flatten]" )
{
	StorageDirectory dir;
	TagUsageSet usage { 4 };
	RecordBatch batch;
	batch.records.push_back( { {}, 1, 0 } );
	batch.ids.push_back( 3 );
	const auto file = dir.path / "chunk";
	const auto stats = writeChunk( file, batch, []( std::uint32_t ) { return std::nullopt; }, usage );
	REQUIRE( stats.records == 0 );
	REQUIRE( stats.missing_definitions == 1 );
	REQUIRE_FALSE( std::filesystem::exists( file ) );
}

TEST_CASE( "PTR batch spill crosses flush boundaries", "[ptr][storage]" )
{
	StorageDirectory dir;
	BucketWriter writer( dir.path, 7 );
	std::vector< MappingEvent > events( 100, MappingEvent { 42, 3, 7, 0, 0 } );
	writer.writeBatch( bucketFor( 42 ), events );
	writer.flush();
	REQUIRE( writer.written() == events.size() );
	REQUIRE( readBucket( bucketPath( dir.path, bucketFor( 42 ) ) ).size() == events.size() );
}

TEST_CASE( "PTR parser handles sparse definitions, unknown actions and raw metadata", "[ptr][parser]" )
{
	StorageDirectory dir;
	const auto file = dir.path / "update";
	writeUpdate( file, R"([36,1,[[1,[[3,"tag\u0000name"]]]]])" );
	REQUIRE( std::get< DefinitionsUpdate >( parseUpdateFile( file ) ).tag_ids_to_tags.at( 3 ) == "tagname" );
	writeUpdate( file, R"([34,1,[[0,[[2,[[3,[42]]]],[1,[[4,[5,6]]]]]]]])" );
	const auto content = std::get< ContentUpdate >( parseUpdateFile( file ) );
	REQUIRE( content.mappings_add.empty() );
	REQUIRE( content.mappings_delete.size() == 1 );
	REQUIRE( content.mappings_delete.front().hash_ids == std::vector< int > { 5, 6 } );
	writeUpdate( file, R"([37,1,[[[17,["abc"],10,20]],30]])" );
	const auto metadata = std::get< MetadataUpdate >( parseUpdateFile( file ) );
	REQUIRE( metadata.updates.at( 0 ).index == 17 );
	REQUIRE( metadata.next_update_due == 30 );
	writeUpdate( file, "[34,1," );
	REQUIRE_THROWS( parseUpdateFile( file ) );
}

TEST_CASE( "PTR rejects truncated relationships", "[ptr][storage]" )
{
	StorageDirectory dir;
	const auto file = dir.path / RELATIONS_FILENAME;
	writeRelationsFile(
		file,
		{ { 1, 2, EventOp::Add } },
		{},
		[]( std::uint32_t id ) { return std::optional< std::string_view > { id == 1 ? "a" : "b" }; } );
	std::filesystem::resize_file( file, std::filesystem::file_size( file ) - 1 );
	REQUIRE_THROWS( readRelationsFile( file ) );
}
} // namespace idhan::hydrus::ptr::test
