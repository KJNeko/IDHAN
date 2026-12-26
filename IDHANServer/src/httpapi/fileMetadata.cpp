#include "fileMetadata.hpp"

#include <folly/coro/Collect.h>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "apiAuth.hpp"
#include "collectRecordInfo.hpp"
#include "filesystem/PathHelpers.hpp"
#include "filesystem/recordFilePath.hpp"
#include "idhan/SHA256.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "metadata/RecordMetadata.hpp"
#include "modules/ModuleLoader.hpp"
#include "recordValidator.hpp"
#include "records.hpp"

namespace idhan::httpapi
{

constexpr std::size_t metadata_concurrency { 8 };

RecordInfoResponse recordInfoResponse( metadata::RecordInfoEntry entry )
{
	RecordInfoResponse response {
		.record_id = entry.record_id,
		.hashes = { std::move( entry.sha256_hex ) },
		.archive_ids = std::move( entry.archive_ids ),
		.subscription_ids = std::move( entry.subscription_ids ),
		.tags = {},
		.urls = std::move( entry.urls ),
	};
	response.tags.reserve( entry.tags.size() );
	for ( auto& tag : entry.tags ) response.tags.push_back( { std::move( tag.domain ), std::move( tag.text ) } );

	response.size = std::move( entry.size );
	response.mime = std::move( entry.mime );
	response.extension = std::move( entry.extension );
	response.file_mtime = std::move( entry.file_mtime );
	response.file_ctime = std::move( entry.file_ctime );
	response.imported_at = entry.imported_at;
	response.parsed = std::move( entry.parsed );
	response.archive_id = std::move( entry.archive_id );
	response.encrypted = std::move( entry.encrypted );
	response.file_count = std::move( entry.file_count );

	if ( !response.parsed.value_or( false ) ) return response;

	response.simple_type = std::move( entry.simple_type );
	response.extra.emplace( http::JsonDocument { entry.extra_json.value_or( "{}" ) } );
	response.width = std::move( entry.width );
	response.height = std::move( entry.height );
	response.channels = std::move( entry.channels );
	response.phash = std::move( entry.phash_hex );
	response.has_exif = std::move( entry.has_exif );
	response.has_gps = std::move( entry.has_gps );
	response.has_xmp = std::move( entry.has_xmp );
	response.has_iptc = std::move( entry.has_iptc );
	response.has_icc_profile = std::move( entry.has_icc_profile );
	response.lossless = std::move( entry.lossless );
	response.quality = std::move( entry.quality );
	response.chroma_subsampling = std::move( entry.chroma_subsampling );
	response.progressive = std::move( entry.progressive );
	response.comment = std::move( entry.comment );
	response.layers = std::move( entry.layers );
	response.duration = std::move( entry.duration );
	response.bitrate = std::move( entry.bitrate );
	response.framerate = std::move( entry.framerate );
	response.has_audio = std::move( entry.has_audio );
	response.sample_rate = std::move( entry.sample_rate );
	response.frame_count = std::move( entry.frame_count );
	response.loops = std::move( entry.loops );
	return response;
}

static http::HTTPTask< http::JsonResult< RecordInfoResponse > > singleRecordInfo( db::DBContext& db, RecordID id )
{
	auto entry { co_await metadata::collectRecordInfo( id, db ) };
	if ( !entry ) co_return http::Response::error( 404, "Record ID was not found" );

	auto response { recordInfoResponse( std::move( *entry ) ) };
	if ( !response.subscription_ids.empty() )
	{
		db::DBBindings bindings {};
		bindings.bind( response.subscription_ids );
		const auto rows {
			co_await db
				.query(
					//language=postgresql
					R"SQL(
						SELECT s.subscription_id, g.subscription_group_id, g.name, s.values::text
						FROM subscriptions s
						JOIN subscription_groups g USING (subscription_group_id)
						WHERE s.subscription_id = ANY($1)
						ORDER BY s.subscription_id
					)SQL",
					std::move( bindings ) )
				.rows< SubscriptionID, SubscriptionGroupID, std::string, std::string >()
		};

		auto& subscriptions { response.subscriptions.emplace() };
		subscriptions.reserve( rows.size() );
		for ( auto [ subscription_id, group_id, name, parameters ] : rows )
			subscriptions.push_back( { subscription_id, group_id, std::move( name ), { std::move( parameters ) } } );
	}

	if ( !response.archive_ids.empty() )
	{
		db::DBBindings bindings {};
		bindings.bind( response.archive_ids );
		const auto rows {
			co_await db
				.query(
					//language=postgresql
					R"SQL(
						SELECT archive_id, record_id
						FROM archive_metadata
						WHERE archive_id = ANY($1)
						ORDER BY archive_id, record_id
					)SQL",
					std::move( bindings ) )
				.rows< ArchiveID, RecordID >()
		};

		auto& archives { response.archive_records.emplace() };
		archives.reserve( rows.size() );
		for ( const auto& [ archive_id, record_id ] : rows ) archives.push_back( { archive_id, record_id } );
	}

	co_return http::JsonResponse< RecordInfoResponse > { std::move( response ) };
}

http::HTTPTask< http::JsonResult< RecordInfoResponse > > fetchRecordInfo(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id_e { context.parameters().scalar< RecordID >( "record_id" ) };
	if ( !record_id_e ) co_return http::Response::error( 400, record_id_e.error().message );

	co_return co_await singleRecordInfo( db, *record_id_e );
}

http::HTTPTask< http::JsonResult< RecordInfoBatchResponse > > fetchRecordMetadataBatch(
	db::DBContext& db,
	http::JsonBody< FetchRecordMetadataBatchBody > body )
{
	if ( body.value.record_ids.size() > maxMetadataBatchSize )
		co_return http::Response::error(
			400,
			std::format( "Too many record_ids: {} (max {})", body.value.record_ids.size(), maxMetadataBatchSize ) );

	auto response { co_await collectRecordMetadataBatch( db, body.value.record_ids ) };
	co_return http::JsonResponse< RecordInfoBatchResponse > { std::move( response ) };
}

http::HTTPTask< RecordInfoBatchResponse > collectRecordMetadataBatch(
	db::DBContext& db,
	std::span< const RecordID > ids )
{
	// Share a lookup for repeated IDs, then replay the original request order.
	struct Lookup
	{
		std::size_t index;
		std::size_t remaining {};
	};

	std::unordered_map< RecordID, Lookup > lookups;
	std::vector< RecordID > unique_ids;
	unique_ids.reserve( ids.size() );
	std::vector< runtime::Task< std::optional< metadata::RecordInfoEntry > > > tasks;
	tasks.reserve( ids.size() );
	for ( const auto id : ids )
	{
		const auto [ it, inserted ] { lookups.try_emplace( id, Lookup { tasks.size() } ) };
		if ( inserted )
		{
			unique_ids.push_back( id );
			tasks.push_back( metadata::collectRecordFields( id, db ) );
		}
		++it->second.remaining;
	}

	// Tag resolution depends only on IDs. Join both independent reads before replaying duplicates.
	auto [ tags, entries ] = co_await folly::coro::collectAll(
		metadata::collectBatchTags( db, unique_ids ),
		folly::coro::collectAllWindowed( std::move( tasks ), metadata_concurrency ) );
	for ( auto& entry : entries )
	{
		if ( !entry ) continue;
		if ( auto it = tags.find( entry->record_id ); it != tags.end() ) entry->tags = std::move( it->second );
	}

	RecordInfoBatchResponse response {};
	response.records.reserve( ids.size() );
	for ( const auto id : ids )
	{
		auto& [ index, remaining ] { lookups.at( id ) };
		auto& entry { entries[ index ] };
		--remaining;
		if ( !entry )
			response.missing.push_back( id );
		else if ( remaining == 0 )
			response.records.push_back( recordInfoResponse( std::move( *entry ) ) );
		else
			response.records.push_back( recordInfoResponse( *entry ) );
	}

	co_return response;
}

http::HTTPTask< std::expected< filesystem::VerifiedRecordPath, http::Response > > recordFilePathForScan(
	db::DBContext& db,
	const RecordID record_id )
{
	auto resolved { co_await filesystem::findPresentRecordFilePath( db, record_id ) };
	if ( !resolved ) co_return std::unexpected( http::Response::error( 503, resolved.error() ) );

	if ( !*resolved )
		co_return std::unexpected(
			http::Response::error( 404, std::format( "Record {} is not stored in any cluster", record_id ) ) );

	co_return std::move( **resolved );
}

http::HTTPTask< std::expected< void, http::Response > > parseAndStoreRecordMetadata(
	db::DBContext& db,
	const RecordID record_id )
{
	db::DBBindings mime_bindings {};
	mime_bindings.bind( record_id );
	const auto mime_rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    mime_id
					FROM file_info
					WHERE record_id = $1
				)SQL",
				std::move( mime_bindings ) )
			.rows< std::optional< MimeID > >()
	};

	if ( mime_rows.empty() )
		co_return std::unexpected(
			http::Response::error(
				400,
				std::format(
					"Record {} does not exist or does not have any file info associated with it", record_id ) ) );

	const auto mime_id_opt { std::get< 0 >( mime_rows.row( 0 ) ) };
	if ( !mime_id_opt )
		co_return std::unexpected(
			http::Response::error(
				400,
				std::format(
					"Record {} does not have any mime associated with it, Cannot parse metadata", record_id ) ) );

	const auto mime_id { *mime_id_opt };
	if ( modules::ModuleLoader::instance().getParserFor( mime_id ).empty() )
		co_return std::unexpected(
			http::Response::error( 400, std::format( "No parser found for mime id {}", mime_id ) ) );

	auto path { co_await recordFilePathForScan( db, record_id ) };
	if ( !path ) co_return std::unexpected( std::move( path.error() ) );

	auto parsed {
		co_await idhan::metadata::parseAndStoreRecordMetadata( db, record_id, mime_id, path->cluster(), path->path() )
	};
	if ( !parsed ) co_return std::unexpected( http::Response::error( parsed.error().status, parsed.error().message ) );

	co_return {};
}

http::HTTPTask< http::JsonResult< RecordInfoResponse > > scanRecordMetadata(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id_e { context.parameters().scalar< RecordID >( "record_id" ) };
	if ( !record_id_e ) co_return http::Response::error( 400, record_id_e.error().message );
	const auto record_id { *record_id_e };

	auto scanned { co_await parseAndStoreRecordMetadata( db, record_id ) };
	if ( !scanned ) co_return std::move( scanned.error() );

	co_return co_await singleRecordInfo( db, record_id );
}

} // namespace idhan::httpapi
