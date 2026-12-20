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
#include "ptr/flatten/TagSearch.hpp"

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

TEST_CASE( "PTR relationship removals survive compaction and alias replacement", "[ptr][flatten]" )
{
	StorageDirectory dir;
	const auto out = dir.path / "compact";
	std::ofstream( dir.path / "ptr_metadata.json" )
	    << R"({"updates":[{"index":1,"hashes":["defs","adds"]},{"index":2,"hashes":["changes"]},{"index":3,"hashes":["last"]}]})";
	writeUpdate(
		dir.path / "defs.ptrupdate",
		R"([36,1,[[1,[[1,"r-18g"],[2,"guro"],[3,"rating:explicit"],[4,"old"],[5,"other"]]]]])" );
	writeUpdate(
		dir.path / "adds.ptrupdate", R"([34,1,[[2,[[0,[[1,2],[1,3],[1,4]]]]],[1,[[0,[[1,2],[4,3],[5,3]]]]]]])" );
	writeUpdate(
		dir.path / "changes.ptrupdate",
		R"([34,1,[[2,[[0,[[1,2]]],[1,[[1,2],[1,3]]]]],[1,[[1,[[1,2]]],[0,[[1,3],[4,2],[5,2]]]]]]])" );
	writeUpdate( dir.path / "last.ptrupdate", R"([34,1,[[2,[[0,[[1,3]]]]],[1,[[1,[[5,2]]]]]]])" );

	const auto result = runFlatten(
		dir.path, out, {}, { .required_free_bytes = 0, .scan_thread_count = 3, .collapse_thread_count = 1 } );
	INFO( result.message );
	REQUIRE( result.success );
	const auto relations = readRelationsFile( out / result.manifest.relations_file );
	const auto check = []( const auto& records, unsigned a, unsigned b, EventOp op )
	{
		REQUIRE(
			std::ranges::any_of( records, [ & ]( const auto& r ) { return r.a == a && r.b == b && r.op == op; } ) );
	};

	REQUIRE( relations.parents.size() == 3 );
	check( relations.parents, 1, 2, EventOp::Delete );
	check( relations.parents, 1, 3, EventOp::Add );
	check( relations.parents, 1, 4, EventOp::Add );

	REQUIRE( relations.siblings.size() == 6 );
	check( relations.siblings, 1, 2, EventOp::Delete );
	check( relations.siblings, 1, 3, EventOp::Add );
	check( relations.siblings, 4, 3, EventOp::Delete );
	check( relations.siblings, 4, 2, EventOp::Add );
	check( relations.siblings, 5, 3, EventOp::Delete );
	check( relations.siblings, 5, 2, EventOp::Delete );
}

TEST_CASE( "PTR flatten retires prior generations only after successful publication", "[ptr][flatten]" )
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
	REQUIRE( chunk.records.front().add_tag_ids == std::vector< std::uint32_t > { 3 } );
	REQUIRE( chunk.records.front().del_tag_ids == std::vector< std::uint32_t > { 2 } );
	const auto relations = readRelationsFile( out / manifest.relations_file );
	REQUIRE( relations.parents.size() == 1 );
	REQUIRE( relations.siblings.size() == 1 );
	REQUIRE( relations.parents.front().op == EventOp::Delete );
	REQUIRE( relations.siblings.front().a == 6 );
	REQUIRE( relations.siblings.front().b == 3 );
	REQUIRE( manifest.stats.used_tags == 3 );
	REQUIRE(
		readChunk( out / manifest.chunks.back().file ).records.front().add_tag_ids
	    == std::vector< std::uint32_t > { 2 } );
	std::vector< TagDefinition > tags;
	readTagDictionary(
		out / manifest.tags_file,
		manifest.stats.used_tags,
		[ & ]( const auto& batch )
		{
			tags.append_range( batch );
			return true;
		} );
	REQUIRE( tags.size() == 3 );
	REQUIRE( tags[ 0 ].ptr_tag_id == 2 );
	REQUIRE( tags[ 0 ].tag == "a" );
	REQUIRE( tags[ 1 ].ptr_tag_id == 3 );
	REQUIRE( tags[ 1 ].tag == "b" );
	REQUIRE( tags[ 2 ].ptr_tag_id == 6 );
	REQUIRE( tags[ 2 ].tag == "c" );

	const auto previous = ( out / manifest.tags_file ).parent_path();
	const auto older = out / "generation-0123456789abcdef";
	std::filesystem::create_directory( older );
	std::ofstream( older / "chunk-00000.idhanptr" ) << "old";
	const auto checkpoint = out / ( "imported-" + std::string( 64, 'a' ) + ".json" );
	std::ofstream( checkpoint ) << "[]";
	const auto unrelated = out / "generation-backup";
	std::filesystem::create_directory( unrelated );
	std::ofstream( unrelated / "chunk-00000.idhanptr" ) << "keep";
	std::ofstream( out / "imported-notes.json" ) << "keep";
	const auto link = out / "generation-aaaaaaaaaaaaaaaa";
	std::error_code ec;
	std::filesystem::create_directory_symlink( unrelated, link, ec );

	FlattenCallbacks cancel;
	cancel.cancelled = [] { return true; };
	REQUIRE( runFlatten( dir.path, out, cancel, options ).cancelled );
	REQUIRE( readManifest( out ).relations_file == manifest.relations_file );

	bool publishing = false;
	cancel.statsUpdated = [ & ]( const FlattenLiveStats& stats ) { publishing = stats.stage == FlattenStage::Publish; };
	cancel.cancelled = [ & ] { return publishing; };
	REQUIRE( runFlatten( dir.path, out, cancel, options ).cancelled );
	REQUIRE( readManifest( out ).relations_file == manifest.relations_file );

	REQUIRE( std::filesystem::exists( checkpoint ) );
	REQUIRE( std::filesystem::exists( older ) );
	REQUIRE( readChunk( out / manifest.chunks.front().file ).records.front().del_tag_ids.size() == 1 );
	options.discard_terminal_deletes = true;

	const auto second = runFlatten( dir.path, out, {}, options );
	REQUIRE( second.success );
	REQUIRE( second.manifest.stats.mappings_after_collapse == 2 );
	REQUIRE( second.manifest.relations_file != manifest.relations_file );
	REQUIRE( second.manifest.tags_file != manifest.tags_file );
	REQUIRE_FALSE( std::filesystem::exists( previous ) );
	REQUIRE_FALSE( std::filesystem::exists( older ) );
	REQUIRE_FALSE( std::filesystem::exists( checkpoint ) );
	REQUIRE( std::filesystem::exists( unrelated / "chunk-00000.idhanptr" ) );
	REQUIRE( std::filesystem::exists( out / "imported-notes.json" ) );
	if ( !ec ) REQUIRE( std::filesystem::is_symlink( link ) );
	REQUIRE( std::filesystem::exists( out / second.manifest.tags_file ) );
	REQUIRE( readManifest( out ).tags_file == second.manifest.tags_file );
	REQUIRE( readChunk( out / second.manifest.chunks.front().file ).records.front().del_tag_ids.empty() );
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
	readTagDictionary(
		out / fresh.manifest.tags_file,
		0,
		[]( const auto& )
		{
			FAIL( "Empty dictionary returned a tag batch" );
			return false;
		} );

	options.discard_terminal_deletes = false;
	const auto keep = runFlatten( dir.path, out, {}, options );
	REQUIRE( keep.success );
	REQUIRE_FALSE( keep.manifest.discard_terminal_deletes );
	REQUIRE( keep.manifest.chunks.size() == 1 );
	REQUIRE( keep.manifest.stats.mappings_after_collapse == 1 );
	const auto chunk = readChunk( out / keep.manifest.chunks.front().file );
	REQUIRE( chunk.records.size() == 1 );
	REQUIRE( chunk.records.front().add_tag_ids.empty() );
	REQUIRE( chunk.records.front().del_tag_ids == std::vector< std::uint32_t > { 2 } );

	std::ofstream( dir.path / "ptr_metadata.json" )
	    << R"({"updates":[{"index":1,"hashes":["defs","add"]},{"index":2,"hashes":["del"]},{"index":3,"hashes":["add"]}]})";
	options.discard_terminal_deletes = true;
	const auto readded = runFlatten( dir.path, out, {}, options );
	REQUIRE( readded.success );
	REQUIRE( readded.manifest.stats.events_collapsed == 2 );
	const auto restored = readChunk( out / readded.manifest.chunks.at( 0 ).file );
	REQUIRE( restored.records.at( 0 ).del_tag_ids.empty() );
	REQUIRE( restored.records.at( 0 ).add_tag_ids == std::vector< std::uint32_t > { 2 } );
}

TEST_CASE( "Compact SHA256 search combines active tags across chunks", "[ptr][storage]" )
{
	StorageDirectory dir;
	const auto out = dir.path / "compact";
	const std::string hash( 64, 'a' );
	std::ofstream( dir.path / "ptr_metadata.json" )
	    << R"({"updates":[{"index":1,"hashes":["defs","adds"]},{"index":2,"hashes":["del"]}]})";
	writeUpdate(
		dir.path / "defs.ptrupdate",
		R"([36,1,[[0,[[1,")" + hash + R"("],[2,")" + hash + R"("],[3,")" + std::string( 64, 'b' )
	        + R"("]]],[1,[[2,"z"],[3,"artist:a"],[4,"removed"],[5,"other"]]]]])" );
	writeUpdate( dir.path / "adds.ptrupdate", R"([34,1,[[0,[[0,[[2,[1,2]],[3,[2]],[4,[1]],[5,[3]]]]]]]])" );
	writeUpdate( dir.path / "del.ptrupdate", R"([34,1,[[0,[[1,[[4,[1]]]]]]]])" );

	FlattenOptions options { .max_records_per_chunk = 1, .required_free_bytes = 0 };
	options.discard_terminal_deletes = false;
	const auto result = runFlatten( dir.path, out, {}, options );
	REQUIRE( result.success );
	REQUIRE( result.manifest.chunks.size() == 3 );

	const auto digest = decodeSha256Hex( std::string( 64, 'A' ) ).value();
	const auto tags = findCompactTags( out, digest );
	REQUIRE( tags.value() == std::vector< std::string > { "artist:a", "z" } );
	REQUIRE( findCompactTags( out, {} ).value().empty() );
	REQUIRE_FALSE( findCompactTags( out, digest, []( auto, auto ) { return false; } ) );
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

TEST_CASE( "PTR dictionary streams sparse IDs across blocks and rejects truncation", "[ptr][storage]" )
{
	StorageDirectory dir;
	const auto file = dir.path / TAGS_FILENAME;
	TagUsageSet usage { 140000 };
	for ( std::uint32_t id = 0; id < usage.capacity(); id += 2 ) usage.mark( id );
	const TagLookup lookup = []( std::uint32_t ) { return std::optional< std::string_view > { "tag" }; };
	REQUIRE_FALSE( writeTagDictionary( file, usage, lookup, [] { return true; } ) );
	REQUIRE( writeTagDictionary( file, usage, lookup ) );
	std::size_t count {};
	const auto consume = [ & ]( const auto& tags )
	{
		for ( const auto& tag : tags )
		{
			if ( tag.ptr_tag_id != 2 * count || tag.tag != "tag" ) FAIL( "Incorrect dictionary entry" );
			++count;
		}
		return true;
	};
	REQUIRE_THROWS( readTagDictionary( file, usage.count() + 1, consume ) );
	readTagDictionary( file, usage.count(), consume );
	REQUIRE( count == usage.count() );
	count = 0;
	std::filesystem::resize_file( file, std::filesystem::file_size( file ) - 1 );
	REQUIRE_THROWS( readTagDictionary( file, usage.count(), consume ) );
}

TEST_CASE( "PTR compact tag index supports sparse lookups across dictionary blocks", "[ptr][storage]" )
{
	StorageDirectory dir;
	const auto file = dir.path / TAGS_FILENAME;
	TagUsageSet usage { 70001 };
	for ( std::uint32_t id = 0; id < 65536; ++id ) usage.mark( id );
	usage.mark( 70000 );
	const TagLookup lookup = []( std::uint32_t id ) -> std::optional< std::string_view >
	{ return id == 70000 ? "artist:last" : "tag"; };
	REQUIRE( writeTagDictionary( file, usage, lookup ) );

	const auto index = dir.path / "index";
	std::vector< std::size_t > progress;
	{
		DefinitionWriter writer( index );
		indexTagDictionary(
			file,
			usage.count(),
			writer,
			[ & ]( std::size_t count )
			{
				progress.push_back( count );
				return true;
			} );
	}

	REQUIRE( progress == std::vector< std::size_t > { 65536, 65537 } );
	const DefinitionReader reader( index );
	REQUIRE( reader.definedTagCount() == usage.count() );
	REQUIRE( reader.tag( 70000 ) == "artist:last" );
	REQUIRE_FALSE( reader.tag( 65536 ) );
	REQUIRE( reader.tag( 0 ) == "tag" );
	REQUIRE( reader.tag( 65535 ) == "tag" );
}

TEST_CASE( "PTR rejects truncated relationships", "[ptr][storage]" )
{
	StorageDirectory dir;
	TagUsageSet usage { 3 };
	const auto file = dir.path / RELATIONS_FILENAME;
	writeRelationsFile(
		file,
		{ { 1, 2, EventOp::Add } },
		{},
		[]( std::uint32_t id ) { return std::optional< std::string_view > { id == 1 ? "a" : "b" }; },
		usage );
	std::filesystem::resize_file( file, std::filesystem::file_size( file ) - 1 );
	REQUIRE_THROWS( readRelationsFile( file ) );
}
} // namespace idhan::hydrus::ptr::test
