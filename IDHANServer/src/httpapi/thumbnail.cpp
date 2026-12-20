#include "thumbnail.hpp"

#include <folly/FileUtil.h>
#include <folly/coro/Collect.h>
#include <folly/executors/GlobalExecutor.h>
#include <json/reader.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <expected>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <ranges>
#include <span>
#include <sstream>
#include <unistd.h>
#include <utility>
#include <vector>

#include "Config.hpp"
#include "IDHANTypes.hpp"
#include "apiAuth.hpp"
#include "db/LookupCaches.hpp"
#include "filesystem/PathHelpers.hpp"
#include "filesystem/clusters/clusterIdentity.hpp"
#include "idhan/SHA256.hpp"
#include "idhan/db/DBBindings.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/http/response/FileResponse.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/io/IOUring.hpp"
#include "jobs.hpp"
#include "jobs/JobContext.hpp"
#include "modules/CallInput.hpp"
#include "modules/ModuleLoader.hpp"
#include "paths.hpp"
#include "recordValidator.hpp"

namespace idhan::httpapi
{

static std::mutex thumbnail_stats_mutex;
static caching::CacheCounters thumbnail_stats;

caching::CacheCounters thumbnailCacheCounters()
{
	std::lock_guard lock { thumbnail_stats_mutex };
	return thumbnail_stats;
}

[[nodiscard]] static std::filesystem::path thumbnailPath( const std::string_view hex, const std::size_t size )
{
	return getThumbnailsPath() / std::format( "t{}", hex.substr( 0, 2 ) ) / std::format( "{}.{}.webp", hex, size );
}

[[nodiscard]] static bool isCachedThumbnail( const std::filesystem::path& path )
{
	std::error_code error {};
	if ( !std::filesystem::is_regular_file( path, error ) ) return false;

	const auto size { std::filesystem::file_size( path, error ) };
	return !error && size > 0;
}

[[nodiscard]] static std::expected< Json::Value, std::string > parseExtra( const std::string& document )
{
	Json::CharReaderBuilder builder {};
	Json::Value extra {};
	std::string errors {};
	std::istringstream stream { document };

	if ( !Json::parseFromStream( builder, stream, &extra, &errors ) )
		return std::unexpected( std::format( "stored metadata is not valid JSON: {}", errors ) );

	return extra;
}

[[nodiscard]] static runtime::Task< std::expected< void, std::string > > cacheThumbnail(
	const std::filesystem::path path,
	const std::span< const std::byte > bytes )
{
	auto& uring { IOUring::getInstance() };

	const int created { co_await uring.createDirectories( path.parent_path() ) };
	if ( created < 0 )
		co_return std::unexpected( std::format( "could not create cache directory: {}", std::strerror( -created ) ) );

	static std::atomic< std::uint64_t > temporary_id { 0 };
	const auto temporary {
		path.parent_path() / std::format( ".{}.{}.tmp", path.filename().string(), temporary_id.fetch_add( 1 ) )
	};

	const int descriptor { co_await uring.openFile( temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600 ) };
	if ( descriptor < 0 )
		co_return std::unexpected( std::format( "could not create cache file: {}", std::strerror( -descriptor ) ) );

	FileIOUring file { descriptor, 0, FileIOUring::ReadWrite };
	std::string failure {};
	try
	{
		co_await file.write( bytes );
	}
	catch ( const std::exception& error )
	{
		failure = std::format( "could not write cache file: {}", error.what() );
	}

	if ( failure.empty() )
	{
		const int synced { co_await file.sync() };
		if ( synced < 0 ) failure = std::format( "could not sync cache file: {}", std::strerror( -synced ) );
	}

	const int closed { co_await file.close() };
	if ( failure.empty() && closed < 0 )
		failure = std::format( "could not close cache file: {}", std::strerror( -closed ) );

	if ( !failure.empty() )
	{
		(void)co_await uring.removeFile( temporary );
		co_return std::unexpected( std::move( failure ) );
	}

	const int renamed { co_await uring.renameFile( temporary, path ) };
	if ( renamed < 0 )
	{
		(void)co_await uring.removeFile( temporary );
		co_return std::unexpected( std::format( "could not publish cache file: {}", std::strerror( -renamed ) ) );
	}

	co_return {};
}

static http::HTTPTask< http::Response > serveCachedThumbnail(
	const http::RequestContext& context,
	const std::filesystem::path& path,
	const std::string_view hex )
{
	auto file_e { folly::File::makeFile( path.c_str(), O_RDONLY ) };
	if ( !file_e ) co_return http::Response::error( 500, "Generated thumbnail could not be opened" );

	auto file { std::move( *file_e ) };
	struct stat status {};
	if ( ::fstat( file.fd(), &status ) != 0 || !S_ISREG( status.st_mode ) || status.st_size == 0 )
		co_return http::Response::error( 500, "Generated thumbnail is invalid" );

	http::FileMetadata metadata {
		.size = static_cast< std::uint64_t >( status.st_size ),
		.modified = std::chrono::system_clock::from_time_t( status.st_mtime ),
		.changed = std::chrono::system_clock::from_time_t( status.st_ctime ),
		.etag = std::format( "{:x}-{:x}", status.st_mtime, status.st_size ),
		.content_type = "image/webp",
		.filename = std::format( "{}.webp", hex ),
	};
	co_return co_await http::FileResponse::create( context, std::move( file ), std::move( metadata ) );
}

enum class ThumbnailMode
{
	Fetch,
	Regenerate,
	PreGenerate
};

struct PreparedThumbnail
{
	std::filesystem::path path;
	std::string hex;
	bool cache_hit;
	std::vector< std::byte > uncached_bytes;
};

struct ThumbnailError
{
	std::uint16_t status;
	std::string message;
};

static runtime::Task< std::expected< PreparedThumbnail, ThumbnailError > > prepareThumbnail(
	db::DBContext& db,
	const RecordID record_id,
	const std::size_t size,
	const ThumbnailMode mode )
{
	auto sha256 { db::cache::recordHashes().lookup( record_id ) };
	db::DBBindings bindings {};
	bindings.bind( record_id );
	bindings.bind( sha256.has_value() );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    file_info.mime_id,
					    CASE WHEN $2 THEN NULL ELSE (SELECT sha256 FROM records WHERE record_id = $1) END,
					    file_info.cluster_id,
					    COALESCE(file_info.extension, mime.best_extension, ''),
					    COALESCE(metadata.json::text, '{}')
					FROM file_info
					    LEFT JOIN mime ON mime.mime_id = file_info.mime_id
					    LEFT JOIN metadata USING (record_id)
					WHERE file_info.record_id = $1
					    AND file_info.cluster_id IS NOT NULL
				)SQL",
				std::move( bindings ) )
			.rows<
				std::optional< MimeID >,
				std::optional< std::span< const std::byte > >,
				ClusterID,
				std::string,
				std::string >()
	};
	if ( rows.empty() ) co_return std::unexpected( ThumbnailError { 404, "Record has no file information" } );

	const auto& [ mime_id, sha256_bytes, cluster_id, extension, metadata_document ] { rows.row( 0 ) };
	if ( !sha256 )
	{
		sha256 = SHA256::fromBuffer( sha256_bytes.value() );
		db::cache::recordHashes().insert( record_id, *sha256 );
	}
	const auto hex { sha256->hex() };
	const auto path { thumbnailPath( hex, size ) };
	if ( mode != ThumbnailMode::Regenerate )
	{
		const bool hit { isCachedThumbnail( path ) };
		if ( mode == ThumbnailMode::Fetch )
		{
			std::lock_guard lock { thumbnail_stats_mutex };
			if ( hit )
				++thumbnail_stats.hits;
			else
				++thumbnail_stats.misses;
		}
		if ( hit ) co_return PreparedThumbnail { path, hex, true, {} };
	}

	if ( !mime_id ) co_return std::unexpected( ThumbnailError { 400, "Record has no known MIME type" } );

	const auto thumbnailers { modules::ModuleLoader::instance().getThumbnailerFor( *mime_id ) };
	if ( thumbnailers.empty() )
		co_return std::unexpected( ThumbnailError { 400, "No thumbnailer is available for this file type" } );

	auto cluster { co_await filesystem::openCluster( db, cluster_id ) };
	if ( !cluster ) co_return std::unexpected( ThumbnailError { 503, cluster.error() } );

	const auto record_path { cluster->root() / filesystem::getClusterRelativePath( *sha256, extension ) };
	auto input_e { modules::CallInput::forPath( record_path ) };
	if ( !input_e )
		co_return std::unexpected(
			ThumbnailError { 500, std::format( "Record file could not be opened: {}", input_e.error() ) } );

	// Let read-ahead overlap the metadata lookup. The worker can still map the file if the hint fails.
	constexpr std::size_t read_ahead_limit { 16 * 1024 * 1024 };
	if ( input_e->size() > 0 && input_e->size() < read_ahead_limit )
		(void)::posix_fadvise( input_e->fd(), 0, static_cast< off_t >( input_e->size() ), POSIX_FADV_WILLNEED );

	auto extra_e { parseExtra( metadata_document ) };
	if ( !extra_e ) co_return std::unexpected( ThumbnailError { 500, extra_e.error() } );

	db::DBBindings archive_bindings {};
	archive_bindings.bind( record_id );
	const auto archive_rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    archive_metadata.encrypted,
					    encode(records.sha256, 'hex'),
					    archive_map.path
					FROM archive_metadata
					    LEFT JOIN archive_map ON archive_map.archive_id = archive_metadata.archive_id
					    LEFT JOIN records ON records.record_id = archive_map.record_id
					WHERE archive_metadata.record_id = $1
				)SQL",
				std::move( archive_bindings ) )
			.rows< bool, std::optional< std::string >, std::optional< std::string > >()
	};
	for ( const auto& [ encrypted, member_hash, member_path ] : archive_rows )
	{
		( *extra_e )[ "encrypted" ] = encrypted;
		if ( member_hash && member_path ) ( *extra_e )[ *member_hash ] = *member_path;
	}

	auto input { std::make_shared< const modules::CallInput >( std::move( *input_e ) ) };
	modules::RemoteCallData call { .input = std::move( input ), .mime_id = *mime_id, .extra = std::move( *extra_e ) };
	auto thumbnail { co_await thumbnailers.front()->createThumbnailFile( std::move( call ), size, size ) };
	if ( !thumbnail )
		co_return std::unexpected(
			ThumbnailError { 500, std::format( "Thumbnail generation failed: {}", thumbnail.error() ) } );

	const auto bytes { std::span { thumbnail->m_pixel_data } };
	if ( bytes.empty() ) co_return std::unexpected( ThumbnailError { 500, "Thumbnailer returned no data" } );
	const bool cacheable { getThumbnailCachingEnabled() && thumbnail->cache_thumbnail
		                   && std::ranges::contains( getCacheableThumbnailSizes(), size ) };
	if ( !cacheable ) co_return PreparedThumbnail { {}, hex, false, std::move( thumbnail->m_pixel_data ) };

	const auto cached { co_await cacheThumbnail( path, bytes ) };
	if ( !cached )
		co_return std::unexpected(
			ThumbnailError { 500, std::format( "Thumbnail cache write failed: {}", cached.error() ) } );

	{
		std::lock_guard lock { thumbnail_stats_mutex };
		++thumbnail_stats.insertions;
	}
	co_return PreparedThumbnail { path, hex, false, {} };
}

http::HTTPTask< http::Response > recordThumbnailResponse(
	db::DBContext& db,
	http::RequestContext& context,
	const RecordID record_id,
	const FetchThumbnailQuery& parameters )
{
	const auto size { parameters.size.value_or( 256 ) };
	if ( size == 0 || size > 4096 ) co_return http::Response::error( 400, "size must be between 1 and 4096" );

	const auto mode { parameters.regenerate.value_or( false ) ? ThumbnailMode::Regenerate : ThumbnailMode::Fetch };
	auto prepared { co_await prepareThumbnail( db, record_id, size, mode ) };
	if ( !prepared ) co_return http::Response::error( prepared.error().status, std::move( prepared.error().message ) );
	if ( !prepared->path.empty() ) co_return co_await serveCachedThumbnail( context, prepared->path, prepared->hex );

	const auto& bytes { prepared->uncached_bytes };
	auto response {
		http::Response::bytes( 200, folly::IOBuf::copyBuffer( bytes.data(), bytes.size() ), "image/webp" )
	};
	response.message.getHeaders().set( "Cache-Control", "no-store" );
	co_return response;
}

http::HTTPTask< http::EncodedResult< http::RequestBody, "image/webp" > > fetchThumbnail(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< FetchThumbnailQuery > query )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };

	co_return http::encodedResponse< http::RequestBody, "image/webp" >(
		co_await recordThumbnailResponse( db, context, record_id, query.value ) );
}

enum class ThumbnailOutcome
{
	Cached,
	Generated,
	Skipped,
	Failed
};

class ThumbnailProgress final : public JobProgress
{
	mutable std::mutex m_mutex {};
	const std::size_t m_size;
	Json::UInt64 m_cached {}, m_generated {}, m_skipped {}, m_failed {};
	std::string m_last_error {};
	std::chrono::steady_clock::time_point m_updated { std::chrono::steady_clock::now() };

  public:

	explicit ThumbnailProgress( const std::size_t size ) noexcept : m_size( size ) {}

	void record( const ThumbnailOutcome outcome, std::string error = {} )
	{
		{
			std::lock_guard lock { m_mutex };
			switch ( outcome )
			{
				case ThumbnailOutcome::Cached:
					++m_cached;
					break;
				case ThumbnailOutcome::Generated:
					++m_generated;
					break;
				case ThumbnailOutcome::Skipped:
					++m_skipped;
					break;
				case ThumbnailOutcome::Failed:
					++m_failed;
					m_last_error = std::move( error );
					break;
			}

			const auto now { std::chrono::steady_clock::now() };
			if ( now - m_updated < std::chrono::seconds( 1 ) ) return;
			m_updated = now;
		}
		changed();
	}

	using JobProgress::changed;

	[[nodiscard]] Json::Value snapshot() const override
	{
		std::lock_guard lock { m_mutex };
		Json::Value counts {};
		counts[ "kind" ] = "thumbnail_generation";
		counts[ "size" ] = static_cast< Json::UInt64 >( m_size );
		counts[ "processed_count" ] = m_cached + m_generated + m_skipped + m_failed;
		counts[ "cached_count" ] = m_cached;
		counts[ "generated_count" ] = m_generated;
		counts[ "skipped_count" ] = m_skipped;
		counts[ "failed_count" ] = m_failed;
		if ( !m_last_error.empty() ) counts[ "last_error" ] = m_last_error;
		return counts;
	}
};

static runtime::Task<> generateThumbnail(
	db::DBContext& db,
	const RecordID record_id,
	const std::span< const std::byte > hash,
	const std::size_t size,
	ThumbnailProgress& progress )
{
	try
	{
		// Avoid loading metadata or opening the original for an already warm cache.
		if ( isCachedThumbnail( thumbnailPath( SHA256::fromBuffer( hash ).hex(), size ) ) )
		{
			progress.record( ThumbnailOutcome::Cached );
			co_return;
		}

		auto result { co_await prepareThumbnail( db, record_id, size, ThumbnailMode::PreGenerate ) };
		if ( !result )
		{
			if ( result.error().status == 400 || result.error().status == 404 )
				progress.record( ThumbnailOutcome::Skipped );
			else
				progress.record(
					ThumbnailOutcome::Failed, std::format( "Record {}: {}", record_id, result.error().message ) );
		}
		else if ( result->cache_hit )
			progress.record( ThumbnailOutcome::Cached );
		else if ( result->path.empty() )
			progress.record( ThumbnailOutcome::Skipped );
		else
			progress.record( ThumbnailOutcome::Generated );
	}
	catch ( const std::exception& error )
	{
		progress.record( ThumbnailOutcome::Failed, std::format( "Record {}: {}", record_id, error.what() ) );
	}
}

static runtime::Task< Json::Value > generateMissingThumbnails(
	db::DBContext& db,
	const std::size_t size,
	ThumbnailProgress& progress )
{
	const auto configured { config::getSilentDefault< std::int64_t >( "thumbnails", "generation_concurrency", 64 ) };
	const auto concurrency { static_cast< std::size_t >( std::max< std::int64_t >( 1, configured ) ) };
	RecordID cursor {};
	progress.changed();

	const auto last { co_await db.query( "SELECT COALESCE(MAX(record_id), 0) FROM file_info" ).rows< RecordID >() };
	const auto [ last_id ] { last.row( 0 ) };
	while ( cursor < last_id )
	{
		db::DBBindings bindings {};
		bindings.bind( cursor );
		bindings.bind( last_id );
		const auto rows {
			co_await db
				.query(
					//language=postgresql
					R"SQL(
					SELECT f.record_id, r.sha256
					FROM file_info f
					    JOIN records r USING (record_id)
					WHERE f.cluster_id IS NOT NULL
					    AND f.record_id > $1 AND f.record_id <= $2
					ORDER BY f.record_id
					LIMIT 256
				)SQL",
					std::move( bindings ) )
				.rows< RecordID, std::span< const std::byte > >()
		};
		if ( rows.empty() ) break;

		std::vector< runtime::Task<> > tasks;
		tasks.reserve( rows.size() );
		for ( const auto& [ record_id, hash ] : rows )
		{
			cursor = record_id;
			tasks.emplace_back( generateThumbnail( db, record_id, hash, size, progress ) );
		}

		// The hash spans borrow this page. Finish every task before releasing the rows.
		co_await folly::coro::collectAllWindowed( std::move( tasks ), concurrency );
	}

	progress.changed();
	co_return progress.snapshot();
}

static JobTask thumbnailGenerationJob( db::DBContext& db, const std::size_t size )
{
	const auto progress { std::make_shared< ThumbnailProgress >( size ) };
	co_await setJobProgress( progress );
	auto counts { co_await folly::coro::co_withExecutor(
		getJobRuntime().executor(), generateMissingThumbnails( db, size, *progress ) ) };
	co_await setJobResponse( std::move( counts ) );
}

static runtime::Task< http::JsonResult< QueuedJobResponse > > enqueueThumbnailGeneration(
	db::DBContext& db,
	const std::size_t size )
{
	if ( size == 0 || size > 4096 || !std::ranges::contains( getCacheableThumbnailSizes(), size ) )
		co_return http::Response::error( 400, "Choose a configured cacheable thumbnail size between 1 and 4096" );
	if ( !getThumbnailCachingEnabled() ) co_return http::Response::error( 409, "Thumbnail caching is disabled" );

	static std::mutex mutex;
	static std::weak_ptr< JobContext > active;
	std::lock_guard lock { mutex };
	if ( const auto current { active.lock() }; current && !current->done() )
		co_return http::Response::error( 409, "Thumbnail generation is already running" );

	const auto job {
		queueJob( thumbnailGenerationJob( db, size ), std::format( "Generating missing {}px thumbnails", size ) )
	};
	active = job;
	co_return http::JsonResponse< QueuedJobResponse > { { job->id() } };
}

http::HTTPTask< http::JsonResult< QueuedJobResponse > > queueThumbnailGeneration(
	db::DBContext& db,
	http::Query< GenerateThumbnailsQuery > query )
{
	co_return co_await folly::coro::co_withExecutor(
		folly::getGlobalCPUExecutor(), enqueueThumbnailGeneration( db, query.value.size.value_or( 256 ) ) );
}

} // namespace idhan::httpapi
