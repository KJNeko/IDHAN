#include "maintenance.hpp"

#include <folly/executors/GlobalExecutor.h>
#include <folly/io/IOBuf.h>
#include <json/writer.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "IDHANTypes.hpp"
#include "MimeIDs.hpp"
#include "caching/recordCaches.hpp"
#include "db/LookupCaches.hpp"
#include "db/fileInfo.hpp"
#include "filesystem/ThumbnailCache.hpp"
#include "filesystem/clusters/ClusterManager.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/formatBytes.hpp"
#include "idhan/http/request/TemporaryUpload.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "ipc/UniqueFd.hpp"
#include "logging/log.hpp"
#include "metadata/ArchiveEntries.hpp"
#include "mime/identifyMime.hpp"
#include "mime/prescan.hpp"
#include "modules/CallInput.hpp"
#include "modules/ModuleLoader.hpp"
#include "modules/RemoteModule.hpp"
#include "paths.hpp"
#include "tagHelpers.hpp"
#include "thumbnail.hpp"

namespace idhan::httpapi
{

static LookupCacheStats lookupStats( std::string display_name, const caching::CacheStats& stats )
{
	const auto& counters { stats.counters };
	return {
		.display_name = std::move( display_name ),
		.enabled = stats.capacity != 0,
		.entries = stats.entries,
		.used_bytes = stats.used,
		.capacity_bytes = stats.capacity,
		.allocated_bytes = stats.allocated_bytes,
		.hits = counters.hits,
		.misses = counters.misses,
		.hit_rate = counters.hitRate(),
		.insertions = counters.insertions,
		.evictions = counters.evictions,
	};
}

static runtime::Task< http::JsonResult< CacheStatsResponse > > collectCacheStats( const bool include_thumbnail_size )
{
	http::JsonResponse< CacheStatsResponse > response {};
	response.headers.set( "Cache-Control", "no-store" );

	response.value.caches = {
		{ "auth_keys", lookupStats( "(API key digest) -> (expiry)", db::cache::authKeys().stats() ) },
		{ "record_exists", lookupStats( "record_id", caching::recordExistsCache().stats() ) },
		{ "mime", lookupStats( "(mime_id) -> (name, best_extension)", db::cache::mimes().stats() ) },
		{ "record_hashes", lookupStats( "(record_id) -> (sha256)", db::cache::recordHashes().stats() ) },
		{ "record_ids", lookupStats( "(sha256) -> (record_id)", db::cache::recordIdStats() ) },
		{ "tag_exists", lookupStats( "tag_id", tag_cache::existenceStats() ) },
		{ "tag_ids", lookupStats( "(tag_key) -> (tag_id)", db::cache::tagIds().stats() ) },
		{ "tag_names", lookupStats( "(tag_id) -> (tag_text)", db::cache::tagNames().stats() ) },
		{ "tag_metadata",
		  lookupStats( "(tag_id) -> (namespace_id, namespace_text, subtag_text)", tag_cache::metadataStats() ) },
		{ "namespace_names", lookupStats( "(namespace_id) -> (namespace_text)", db::cache::namespaceNames().stats() ) },
		{ "namespaces",
		  lookupStats( "(input_text) -> (namespace_id, namespace_text)", db::cache::namespaces().stats() ) },
		{ "tag_domains", lookupStats( "(tag_domain_id) -> (domain_name)", db::cache::tagDomains().stats() ) },
	};

	const auto counters { thumbnailCacheCounters() };
	auto& thumbnails { response.value.thumbnails };
	thumbnails.writes_enabled = getThumbnailCachingEnabled();
	thumbnails.cacheable_sizes = getCacheableThumbnailSizes();
	thumbnails.hits = counters.hits;
	thumbnails.misses = counters.misses;
	thumbnails.hit_rate = counters.hitRate();
	thumbnails.writes = counters.insertions;
	if ( include_thumbnail_size )
	{
		const auto usage { co_await filesystem::measureThumbnailCache( getThumbnailsPath() ) };
		if ( !usage ) co_return http::Response::error( 500, usage.error() );
		thumbnails.entries = usage->entries;
		thumbnails.used_bytes = usage->used_bytes;
	}

	co_return response;
}

http::HTTPTask< http::JsonResult< CacheStatsResponse > > cacheStats( http::Query< CacheStatsQuery > query )
{
	// Cold cache budgets can read configuration files, even without a thumbnail scan.
	co_return co_await folly::coro::co_withExecutor(
		folly::getGlobalCPUExecutor(), collectCacheStats( query.value.include_thumbnail_size.value_or( false ) ) );
}

static std::string hitRateBar( const std::optional< double > rate )
{
	if ( !rate ) return "—";
	return std::format( R"(<progress aria-label="Hit rate" value="{}"></progress>{:.1f}%)", *rate, *rate * 100 );
}

http::HTTPTask< http::EncodedResult< std::string, "text/html" > > cacheStatsPage( http::Query< CacheStatsQuery > query )
{
	auto result { co_await cacheStats( std::move( query ) ) };
	if ( auto* error = std::get_if< http::Response >( &result ) ) co_return std::move( *error );
	const auto& stats { std::get< http::JsonResponse< CacheStatsResponse > >( result ).value };

	std::string html { R"html(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Cache stats · IDHAN</title>
<style>
:root{color-scheme:light dark}
body{max-width:48rem;margin:4vh auto;padding:0 1rem;font:14px system-ui;font-variant-numeric:tabular-nums}
table{width:100%;border-collapse:collapse;text-align:right}
caption{text-align:left;font-size:1.3rem;font-weight:600;margin-bottom:1rem}
th,td{padding:.65rem .25rem;border-bottom:1px solid #8884}
th:first-child{text-align:left}
tbody th{font:13px monospace;overflow-wrap:anywhere}
progress{display:block;width:100%;height:.6rem;margin-bottom:.25rem;accent-color:#218579}
td:last-child progress{accent-color:#558ad1}
@media(max-width:32rem){tr>:nth-child(2){display:none}body{padding:0 .4rem;font-size:12px}}
</style></head><body>
<table><caption>Cache stats</caption>
<thead><tr><th>Cache</th><th>Entries</th><th>Used / budget</th><th>Hit rate</th></tr></thead>
<tbody>)html" };

	// Names are fixed server identifiers. No request values or cached keys are rendered.
	for ( const auto& [ _, cache ] : stats.caches )
	{
		html += std::format( "<tr><th scope=\"row\">{}</th><td>{}</td><td>", cache.display_name, cache.entries );
		if ( cache.enabled )
			html += std::format(
				R"(<progress aria-label="Usage" value="{}" max="{}"></progress>{} / {})",
				cache.used_bytes,
				cache.capacity_bytes,
				formatBytes( cache.used_bytes ),
				formatBytes( cache.capacity_bytes ) );
		else
			html += "Disabled";
		html += std::format( "</td><td>{}</td></tr>", hitRateBar( cache.hit_rate ) );
	}

	const auto& disk { stats.thumbnails };
	html += std::format(
		R"(<tr><th scope="row">thumbnails</th><td>{}</td><td>{}</td><td>{}</td></tr></tbody></table></body></html>)",
		disk.entries ? std::to_string( *disk.entries ) : "—",
		disk.used_bytes ? formatBytes( *disk.used_bytes ) : "—",
		hitRateBar( disk.hit_rate ) );

	auto response { http::Response::bytes( 200, folly::IOBuf::copyBuffer( html ), "text/html; charset=utf-8" ) };
	response.message.getHeaders().set( "Cache-Control", "no-store" );
	response.message.getHeaders().set( "Referrer-Policy", "no-referrer" );
	co_return http::encodedResponse< std::string, "text/html" >( std::move( response ) );
}

[[nodiscard]] static std::string toCompactJson( const Json::Value& value )
{
	Json::StreamWriterBuilder builder {};
	builder[ "indentation" ] = "";
	return Json::writeString( builder, value );
}

http::HTTPTask< http::JsonResult< SunburstResponse > > sunburst(
	db::DBContext& db,
	[[maybe_unused]] http::RequestContext context )
{
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    t.table_name::text AS table_name,
					    pg_relation_size(quote_ident(t.table_name)::text) AS table_size,
					    i.indexname::text AS index_name,
					    pg_relation_size(i.indexname::regclass) AS index_size
					FROM information_schema.tables t
					    LEFT JOIN pg_indexes i ON i.tablename = t.table_name
					        AND i.schemaname = current_schema()
					WHERE t.table_schema = current_schema()
					    AND t.table_type = 'BASE TABLE'
					ORDER BY
					    t.table_name
				)SQL" )
			.rows< std::string, std::int64_t, std::optional< std::string >, std::optional< std::int64_t > >()
	};

	std::vector< SunburstResponse::SunburstTable > tables {};
	for ( const auto& [ table_name, table_size, index_name, index_size ] : rows )
	{
		if ( tables.empty() || tables.back().name != table_name )
			tables.push_back( SunburstResponse::SunburstTable { table_name, table_size, {} } );

		if ( index_name && index_size )
			tables.back().indexes.push_back( SunburstResponse::SunburstIndex { *index_name, *index_size } );
	}

	co_return http::JsonResponse< SunburstResponse > { { "root", std::move( tables ) } };
}

http::HTTPTask< http::JsonResult< DatabaseStatsResponse > > databaseStats(
	db::DBContext& db,
	[[maybe_unused]] http::RequestContext context )
{
	const auto counts {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    (SELECT count(*) FROM records) AS records,
					    (SELECT count(*) FROM tags) AS tags,
					    (
					        SELECT COALESCE(SUM(GREATEST(child.reltuples, 0)), 0)::bigint
					        FROM pg_inherits AS inheritance
					        JOIN pg_class AS child ON child.oid = inheritance.inhrelid
					        WHERE inheritance.inhparent = to_regclass(current_schema() || '.tag_mappings')
					    ) AS mappings_est
				)SQL" )
			.rows< std::int64_t, std::int64_t, std::int64_t >()
	};

	const auto& [ records, tags, mappings_est ] { counts.row( 0 ) };
	const auto clusters { filesystem::ClusterManager::getInstance().list().size() };

	std::int64_t mappings { mappings_est };
	bool mappings_estimated { true };
	if ( mappings == 0 )
	{
		const auto exact{
			co_await db
					 .query(
						 //language=postgresql
						 R"SQL(
						SELECT
						    COUNT(*) AS n
						FROM tag_mappings
					)SQL" )
					 .rows< std::int64_t >()
		};
		mappings = std::get< 0 >( exact.row( 0 ) );
		mappings_estimated = false;
	}

	co_return http::JsonResponse< DatabaseStatsResponse > { { records, tags, clusters, mappings, mappings_estimated } };
}

http::HTTPTask< http::JsonResult< PurgeThumbnailsResponse > > purgeThumbnails(
	[[maybe_unused]] db::DBContext& db,
	[[maybe_unused]] http::RequestContext context )
{
	log::info( "Starting thumbnail purge from: {}", getThumbnailsPath().string() );

	const auto deleted { co_await folly::coro::co_withExecutor(
		folly::getGlobalCPUExecutor(), filesystem::clearThumbnailCache( getThumbnailsPath() ) ) };
	if ( !deleted )
	{
		log::error( "Error purging thumbnails: {}", deleted.error() );
		co_return http::Response::error( 500, std::format( "Failed to purge thumbnails: {}", deleted.error() ) );
	}

	log::info( "Thumbnail purge complete. Deleted: {}", *deleted );

	co_return http::JsonResponse< PurgeThumbnailsResponse > {
		{ true, static_cast< std::uint64_t >( *deleted ), "Thumbnails purged successfully" }
	};
}

http::HTTPTask< http::JsonResult< MimeListResponse > > listMimes(
	db::DBContext& db,
	[[maybe_unused]] http::RequestContext context )
{
	const auto ids { db::preloadedMimeIds() };
	if ( !ids.empty() && db::cache::mimes().stats().entries == ids.size() )
	{
		MimeListResponse cached;
		for ( const auto id : ids )
		{
			const auto mime { db::cache::mimes().lookup( id ) };
			if ( !mime ) break;
			cached.emplace( std::to_string( id ), mime->name );
		}
		if ( cached.size() == ids.size() ) co_return http::JsonResponse< MimeListResponse > { std::move( cached ) };
	}

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    mime_id,
					    name
					FROM mime
					ORDER BY
					    mime_id
				)SQL" )
			.rows< MimeID, std::string >()
	};

	MimeListResponse response;
	for ( const auto& [ mime_id, name ] : rows ) response.emplace( std::to_string( mime_id ), name );

	co_return http::JsonResponse< MimeListResponse > { std::move( response ) };
}

http::HTTPTask< http::JsonResult< ParseMimeResponse > > parseMime(
	[[maybe_unused]] db::DBContext& db,
	http::RequestContext context,
	http::Query< ParseMimeQuery > query )
{
	const auto content_type { context.message().getHeaders().getSingleOrEmpty( std::string { "Content-Type" } ) };
	if ( content_type != "application/octet-stream" )
		co_return http::Response::error(
			400, std::format( "Content type must be application/octet-stream, was {}", content_type ) );

	const auto filename { query.value.filename.value_or( "" ) };

	auto body { std::move( context ).takeBody() };

	MimeID mime_id { mime_ids::UNKNOWN };
	std::expected< std::shared_ptr< const modules::CallInput >, std::string > input_e {};

	if ( auto* upload { std::get_if< http::TemporaryUpload >( &body ) } )
	{
		if ( upload->size() == 0 ) co_return http::Response::error( 400, "No data provided in POST request" );

		const auto probe { upload->duplicateFile() };
		mime_id = co_await mime::identifyMimeForFd( probe.fd(), upload->size(), filename );

		auto owned { modules::CallInput::forFd( ipc::UniqueFd { std::move( *upload ).releaseFile().release() } ) };
		if ( owned )
			input_e = std::make_shared< const modules::CallInput >( std::move( *owned ) );
		else
			input_e = std::unexpected( std::move( owned.error() ) );
	}
	else
	{
		const auto request_data { std::get< std::unique_ptr< folly::IOBuf > >( body )->to< std::string >() };
		if ( request_data.empty() ) co_return http::Response::error( 400, "No data provided in POST request" );

		const std::span< const std::byte > bytes {
			reinterpret_cast< const std::byte* >( request_data.data() ), request_data.size()
		};

		mime_id = co_await mime::identifyMime( bytes, filename );
		input_e = modules::CallInput::sharedForBytes( bytes );
	}

	if ( mime_id == mime_ids::UNKNOWN )
		co_return http::JsonResponse< ParseMimeResponse > { UnrecognizedMimeResponse {} };

	ParsedMimeResponse response {
		true,
		std::string { mime_ids::mimeName( mime_id ).value() },
		mime_id,
		std::to_underlying( mime_ids::simpleType( mime_id ) ),
		{}
	};

	if ( !input_e.has_value() )
	{
		response.metadata_modules.emplace_back(
			MimeMetadataErrorResponse {
				{}, std::format( "Could not stage the request body for a module: {}", input_e.error() ) } );
	}
	else
	{
		const auto& input { input_e.value() };
		const auto metadata_modules { modules::ModuleLoader::instance().getParserFor( mime_id ) };
		response.metadata_modules.reserve( metadata_modules.size() );
		for ( const auto& metadata_module : metadata_modules )
		{
			const modules::RemoteCallData data { .input = input, .mime_id = mime_id, .extra = {}, .depth = 0 };
			const auto metadata_info_e { co_await metadata_module->parseFile( data ) };
			if ( !metadata_info_e.has_value() )
			{
				response.metadata_modules.emplace_back(
					MimeMetadataErrorResponse { std::string { metadata_module->name() }, metadata_info_e.error() } );
				continue;
			}

			const auto& metadata_info { metadata_info_e.value() };
			MimeMetadataResponse metadata_response {
				std::string { metadata_module->name() },
				{},
				{},
				http::JsonDocument { toCompactJson( metadata_info.m_extra ) }
			};
			const auto* archive { std::get_if< MetadataInfoArchive >( &metadata_info.m_metadata ) };
			if ( archive )
			{
				metadata_response.count.emplace( archive->contained_records.size() );
				metadata_response.uncompressed_size.emplace( archive->m_size );
			}

			response.metadata_modules.emplace_back( std::move( metadata_response ) );
		}
	}

	co_return http::JsonResponse< ParseMimeResponse > { std::move( response ) };
}

http::HTTPTask< http::EncodedResult< http::RequestBody, "image/webp" > > createThumbnail(
	[[maybe_unused]] db::DBContext& db,
	http::RequestContext context )
{
	const auto content_type { context.message().getHeaders().getSingleOrEmpty( std::string { "Content-Type" } ) };
	if ( content_type != "application/octet-stream" )
		co_return http::Response::error(
			400, std::format( "Content type must be octet-stream, was {}", content_type ) );

	auto body { std::move( context ).takeBody() };

	MimeID mime_id { mime_ids::UNKNOWN };
	std::expected< std::shared_ptr< const modules::CallInput >, std::string > input_e {};

	if ( auto* upload { std::get_if< http::TemporaryUpload >( &body ) } )
	{
		if ( upload->size() == 0 ) co_return http::Response::error( 400, "No data provided in POST request" );

		const auto probe { upload->duplicateFile() };
		mime_id = co_await mime::prescanMimeForFd( probe.fd(), upload->size() );

		auto owned { modules::CallInput::forFd( ipc::UniqueFd { std::move( *upload ).releaseFile().release() } ) };
		if ( owned )
			input_e = std::make_shared< const modules::CallInput >( std::move( *owned ) );
		else
			input_e = std::unexpected( std::move( owned.error() ) );
	}
	else
	{
		const auto request_data { std::get< std::unique_ptr< folly::IOBuf > >( body )->to< std::string >() };
		if ( request_data.empty() ) co_return http::Response::error( 400, "No data provided in POST request" );

		const std::span< const std::byte > bytes {
			reinterpret_cast< const std::byte* >( request_data.data() ), request_data.size()
		};

		mime_id = co_await mime::prescanMime( mime::MimeReader { request_data } );
		input_e = modules::CallInput::sharedForBytes( bytes );
	}

	if ( mime_id == mime_ids::UNKNOWN ) co_return http::Response::error( 400, "Failed to detect mime type" );

	const auto metadata_parser { modules::ModuleLoader::instance().getParserFor( mime_id ) };
	if ( metadata_parser.empty() )
		co_return http::Response::error( 500, std::format( "Was unable to find parser for mime id {}", mime_id ) );

	if ( !input_e )
		co_return http::Response::error(
			500, std::format( "Could not stage the request body for a module: {}", input_e.error() ) );

	const auto input { *input_e };

	modules::RemoteCallData call_data { .input = input, .mime_id = mime_id, .extra = {}, .depth = 0 };
	const auto metadata_json { co_await metadata_parser.front()->parseFile( call_data ) };
	if ( !metadata_json )
		co_return http::Response::error(
			500, std::format( "Unable to parse metadata for mime id {} reason: {}", mime_id, metadata_json.error() ) );

	call_data.extra = metadata_json->m_extra;

	if ( const auto* archive { std::get_if< MetadataInfoArchive >( &metadata_json->m_metadata ) } )
		metadata::applyArchiveEntries( call_data.extra, *archive );

	const auto thumbnailers { modules::ModuleLoader::instance().getThumbnailerFor( mime_id ) };
	if ( thumbnailers.empty() )
		co_return http::Response::error( 404, std::format( "No thumbnailer available for mime id {}", mime_id ) );

	const auto thumbnail_data {
		co_await thumbnailers.front()->createThumbnailFile( std::move( call_data ), 128, 128 )
	};
	if ( !thumbnail_data ) co_return http::Response::error( 500, thumbnail_data.error() );

	const auto& thumb_info { *thumbnail_data };
	co_return http::encodedResponse< http::RequestBody, "image/webp" >( http::Response::bytes(
		200,
		folly::IOBuf::copyBuffer( thumb_info.m_pixel_data.data(), thumb_info.m_pixel_data.size() ),
		"image/webp" ) );
}

} // namespace idhan::httpapi
