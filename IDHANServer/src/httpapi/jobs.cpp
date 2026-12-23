#include "jobs.hpp"

#include <folly/ScopeGuard.h>
#include <folly/coro/Collect.h>
#include <folly/io/IOBuf.h>
#include <json/json.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <format>
#include <limits>
#include <map>
#include <mutex>
#include <ranges>
#include <simdjson.h>
#include <span>
#include <string>
#include <vector>

#include "IDHANTypes.hpp"
#include "apiAuth.hpp"
#include "fileMetadata.hpp"
#include "idValidation.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/downloader/url/Url.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "jobs/JobContext.hpp"
#include "jobs/JobTask.hpp"
#include "jobs/UrlDeduplicationProgress.hpp"
#include "jsonBody.hpp"
#include "logging/log.hpp"
#include "db/urlTypes.hpp"
#include "urls/UrlDomain.hpp"
#include "urls/UrlNormalization.hpp"

namespace idhan::httpapi
{

[[nodiscard]] static std::string responseText( const http::Response& response )
{
	const auto* body { std::get_if< std::unique_ptr< folly::IOBuf > >( &response.body ) };
	std::string text { body && *body ? ( *body )->to< std::string >() : std::string { "Unknown error" } };
	simdjson::dom::parser parser;
	simdjson::dom::element document;
	if ( parser.parse( text ).get( document ) == simdjson::SUCCESS )
	{
		std::string_view error;
		if ( document[ "error" ].get_string().get( error ) == simdjson::SUCCESS ) text.assign( error );
	}
	return text;
}

[[nodiscard]] static std::string toCompactJson( const Json::Value& value )
{
	Json::StreamWriterBuilder builder {};
	builder[ "indentation" ] = "";
	return Json::writeString( builder, value );
}

//! JobTaskStatus owns the canonical snapshot so completion fields remain consistent.
template < typename T >
T jobSnapshotField( const Json::Value& field )
{
	if constexpr ( std::same_as< T, std::string > )
	{
		if ( !field.isString() ) throw std::logic_error( "Job snapshot field must be a string" );

		return field.asString();
	}
	else if constexpr ( std::same_as< T, bool > )
	{
		if ( !field.isBool() ) throw std::logic_error( "Job snapshot field must be a boolean" );

		return field.asBool();
	}
	else
	{
		static_assert( std::same_as< T, std::int64_t > );
		if ( !field.isInt64() ) throw std::logic_error( "Job snapshot field must be an integer" );

		return field.asInt64();
	}
}

static JobStatusResponse jobStatusResponse( const std::shared_ptr< JobContext >& job, const bool cleanup )
{
	const auto status { job->status() };
	const auto snapshot { status->snapshot() };
	JobStatusResponse response {
		job->id(),
		jobSnapshotField< std::string >( snapshot[ "job_name" ] ),
		jobSnapshotField< bool >( snapshot[ "continuous" ] ),
		jobSnapshotField< std::string >( snapshot[ "location" ] ),
		{},
		jobSnapshotField< bool >( snapshot[ "completed" ] ),
		jobSnapshotField< std::string >( snapshot[ "status" ] )
	};
	if ( cleanup && response.completed ) status->m_cleanup_requested = true;

	if ( snapshot.isMember( "start_time" ) )
		response.start_time.emplace( jobSnapshotField< std::int64_t >( snapshot[ "start_time" ] ) );

	if ( snapshot.isMember( "end_time" ) )
		response.end_time.emplace( jobSnapshotField< std::int64_t >( snapshot[ "end_time" ] ) );

	if ( snapshot.isMember( "error" ) )
		response.error.emplace( jobSnapshotField< std::string >( snapshot[ "error" ] ) );

	if ( snapshot.isMember( "progress" ) )
		response.progress.emplace( http::JsonDocument { toCompactJson( snapshot[ "progress" ] ) } );

	if ( snapshot.isMember( "response" ) )
		response.response.emplace( http::JsonDocument { toCompactJson( snapshot[ "response" ] ) } );

	return response;
}

http::HTTPTask< http::JsonResult< JobStatusResponse > > jobStatus(
	[[maybe_unused]] db::DBContext& db,
	http::RequestContext context )
{
	const auto job_id_e { context.parameters().scalar< idhan::JobID >( "job_id" ) };
	if ( !job_id_e ) co_return http::Response::error( 400, job_id_e.error().message );

	const auto job { getJobRuntime().getJob( *job_id_e ) };
	if ( !job ) co_return http::Response::error( 404, std::format( "Job {} not found", *job_id_e ) );

	co_return http::JsonResponse< JobStatusResponse > { jobStatusResponse( job, true ) };
}

http::HTTPTask< http::JsonResult< JobsStatusResponse > > jobsStatus(
	[[maybe_unused]] db::DBContext& db,
	http::Query< JobsStatusQuery > query )
{
	const auto cleanup { query.value.cleanup.value_or( false ) };

	JobsStatusResponse response {};
	for ( const auto& job : getJobRuntime().getAllJobs() ) response.jobs.push_back( jobStatusResponse( job, cleanup ) );

	co_return http::JsonResponse< JobsStatusResponse > { std::move( response ) };
}

static JobTask rescanMetadataJob( std::vector< RecordID > record_ids, db::DBContext& db )
{
	const auto executor { getJobRuntime().executor() };

	if ( record_ids.empty() )
	{
		const auto rows { co_await folly::coro::co_withExecutor(
				executor,
				db.query(
					  //language=postgresql
					  R"SQL(
					  SELECT
					      record_id
					  FROM file_info
				  )SQL" )
				  .rows< RecordID >() )
		};
		record_ids.reserve( rows.size() );
		for ( const auto& [ record_id ] : rows ) record_ids.push_back( record_id );
	}

	std::size_t scanned { 0 };
	Json::Value failures { Json::arrayValue };

	for ( const auto record_id : record_ids )
	{
		auto parsed { co_await folly::coro::co_withExecutor( executor, parseAndStoreRecordMetadata( db, record_id ) ) };
		if ( parsed )
		{
			++scanned;
			continue;
		}

		Json::Value failure;
		failure[ "record_id" ] = record_id;
		failure[ "error" ] = responseText( parsed.error() );
		failures.append( std::move( failure ) );
	}

	log::info( "Finished scanning metadata for {} records ({} failed)", scanned, failures.size() );

	Json::Value result;
	result[ "scanned_count" ] = static_cast< Json::UInt64 >( scanned );
	result[ "failed_count" ] = static_cast< Json::UInt64 >( failures.size() );
	result[ "failures" ] = std::move( failures );

	co_await setJobResponse( std::move( result ) );
}

http::HTTPTask< http::JsonResult< QueuedJobResponse > > rescanMetadata(
	db::DBContext& db,
	http::RequestContext context )
{
	std::vector< RecordID > record_ids {};

	const auto* raw_body { std::get_if< std::unique_ptr< folly::IOBuf > >( &context.body() ) };
	const bool has_body { !raw_body || ( *raw_body && ( *raw_body )->computeChainDataLength() > 0 ) };

	if ( has_body )
	{
		auto body_e { readValidatedJsonBody( context ) };
		if ( !body_e ) co_return std::move( body_e.error() );

		simdjson::dom::parser parser;
		simdjson::dom::array records_array {};
		try
		{
			const simdjson::dom::element root { parser.parse( body_e->data(), body_e->size() ) };
			if ( root[ "records" ].get( records_array ) == simdjson::SUCCESS )
			{
				record_ids.reserve( records_array.size() );
				for ( const simdjson::dom::element item : records_array )
				{
					auto id { parsePositiveId< RecordID >( item, "record_id" ) };
					if ( !id ) co_return std::move( id.error() );

					record_ids.push_back( *id );
				}
			}
		}
		catch ( const simdjson::simdjson_error& e )
		{
			co_return http::Response::error( 400, e.what() );
		}
	}

	const auto job { queueJob( rescanMetadataJob( std::move( record_ids ), db ), "Rescanning record metadata" ) };

	co_return http::JsonResponse< QueuedJobResponse > { { job->id() } };
}

class VacuumJobProgress final : public JobProgress
{
	mutable std::mutex m_mutex {};
	db::VacuumProgress m_progress {};

  public:

	void update( const db::VacuumProgress& progress )
	{
		{
			std::lock_guard lock { m_mutex };
			m_progress = progress;
		}
		changed();
	}

	[[nodiscard]] Json::Value snapshot() const override
	{
		std::lock_guard lock { m_mutex };
		Json::Value result;
		result[ "kind" ] = "database_vacuum";
		result[ "total_count" ] = static_cast< Json::UInt64 >( m_progress.total );
		result[ "completed_count" ] = static_cast< Json::UInt64 >( m_progress.completed );
		result[ "failed_count" ] = static_cast< Json::UInt64 >( m_progress.failures.size() );
		if ( !m_progress.current_table.empty() ) result[ "phase" ] = m_progress.current_table;
		for ( const auto& failure : m_progress.failures ) result[ "failures" ].append( failure );
		return result;
	}
};

static JobTask databaseVacuumJob( db::DBContext& db )
{
	const auto progress = std::make_shared< VacuumJobProgress >();
	co_await setJobProgress( progress );
	co_await folly::coro::co_withExecutor(
		getJobRuntime().executor(),
		db.vacuumAnalyze( [ &progress ]( const db::VacuumProgress& state ) { progress->update( state ); } ) );
	auto result = progress->snapshot();
	const bool failed = result.isMember( "failures" );
	co_await setJobResponse( std::move( result ) );
	if ( failed ) throw std::runtime_error( "Some tables could not be vacuumed. See job details." );
}

http::HTTPTask< http::JsonResult< QueuedJobResponse > > queueDatabaseVacuum(
	db::DBContext& db,
	[[maybe_unused]] http::RequestContext context )
{
	static std::mutex mutex;
	static std::weak_ptr< JobContext > active;
	std::lock_guard lock { mutex };
	if ( const auto current = active.lock(); current && !current->done() )
		co_return http::Response::error( 409, "Database vacuum is already running" );

	const auto job = queueJob( databaseVacuumJob( db ), "Vacuum and analyze database" );
	active = job;
	co_return http::JsonResponse< QueuedJobResponse > { { job->id() } };
}

struct UrlDeduplicationGroup
{
	std::vector< UrlID > ids {};
	UrlID preferred_type_id { std::numeric_limits< UrlID >::max() };
	std::string preferred_type { "unknown" };
};

struct UrlSurvivorPreparation
{
	UrlID survivor {};
	std::optional< UrlID > collision {};
};

//! Reserve the lowest ID's preferred type before removing any members. This preserves
//! the global type preference even if a later batch fails and the job is rerun.
static runtime::Task< UrlSurvivorPreparation > prepareUrlSurvivor(
	db::DBContext& db,
	const UrlID survivor,
	std::string url,
	UrlID preferred_id,
	std::string preferred_type )
{
	auto transaction { co_await db.transaction() };
	co_await transaction
			 .query(
				 //language=postgresql
				 R"SQL(
				LOCK TABLE urls IN SHARE ROW EXCLUSIVE MODE
			)SQL" )
			 .result();
	db::DBBindings bindings {};
	bindings.bind( survivor );
	bindings.bind( url );
	const auto rows {
		co_await transaction
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    url_id,
					    url_type::text
					FROM urls
					WHERE url_id = $1
					    OR url = $2
					ORDER BY
					    url_id
					FOR UPDATE
				)SQL",
				std::move( bindings ) )
			.rows< UrlID, std::string >()
	};
	std::optional< UrlID > collision {};
	bool found_survivor {};
	for ( const auto& [ id, type ] : rows )
	{
		if ( id == survivor )
			found_survivor = true;
		else
			collision = id;

		if ( type != "unknown" && id <= preferred_id )
		{
			preferred_id = id;
			preferred_type = type;
		}
	}

	if ( !found_survivor ) throw std::runtime_error( "A URL survivor was removed during deduplication; rerun the job" );

	const auto winner { collision.has_value() ? std::min( survivor, collision.value() ) : survivor };
	db::DBBindings type_bindings {};
	type_bindings.bind( winner );
	type_bindings.bind( preferred_type );
	co_await transaction
		.query(
			//language=postgresql
			R"SQL(
				UPDATE
				    urls
				SET url_type = $2::UrlType
				WHERE url_id = $1
				    AND url_type <> $2::UrlType
			)SQL",
			std::move( type_bindings ) )
		.result();
	co_await transaction.commit();
	co_return UrlSurvivorPreparation { winner, collision };
}

//! Each transaction moves up to 1000 record mappings and 1000 session references.
//! Parent row locks prevent new references to the loser while it is removed.
static runtime::Task<> mergeUrlInChunks(
	db::DBContext& db,
	const UrlID survivor,
	const UrlID loser,
	std::shared_ptr< jobs::UrlDeduplicationProgress > progress )
{
	for ( ;; )
	{
		auto transaction { co_await db.transaction() };
		db::DBBindings locks {};
		locks.bind( std::vector< UrlID > { survivor, loser } );
		const auto held {
			co_await transaction
				.query(
					//language=postgresql
					R"SQL(
						SELECT
						    url_id
						FROM urls
						WHERE url_id = ANY ($1::integer[])
						ORDER BY
						    url_id
						FOR UPDATE
					)SQL",
					std::move( locks ) )
				.rows< UrlID >()
		};
		if ( held.size() != 2 ) throw std::runtime_error( "URL rows changed during merging; rerun the job" );

		db::DBBindings bindings {};
		bindings.bind( survivor );
		bindings.bind( loser );
		const auto moved {
			co_await transaction
				.query(
					//language=postgresql
					R"SQL(
						WITH batch AS (
						    SELECT record_id
						    FROM url_mappings
						    WHERE url_id = $2
						    ORDER BY record_id
						    LIMIT 1000
						),
						removed AS (
						    DELETE FROM url_mappings AS mapping
						    USING batch
						    WHERE mapping.url_id = $2 AND mapping.record_id = batch.record_id
						    RETURNING mapping.record_id
						),
						moved AS (
						    INSERT INTO url_mappings (record_id, url_id)
						    SELECT record_id, $1 FROM removed
						    ON CONFLICT DO NOTHING
						)
						SELECT count(*) FROM removed
					)SQL",
					std::move( bindings ) )
				.rows< std::int64_t >()
		};
		const auto moved_count { std::get< 0 >( moved.row( 0 ) ) };
		db::DBBindings work_bindings {};
		work_bindings.bind( survivor );
		work_bindings.bind( loser );
		const auto moved_work {
			co_await transaction
				.query(
					R"SQL(
						WITH batch AS (
						    SELECT session_url_id
						    FROM session_urls_status
						    WHERE url_id = $2
						    ORDER BY session_url_id
						    LIMIT 1000
						), moved AS (
						    UPDATE session_urls_status AS work SET url_id = $1
						    FROM batch
						    WHERE work.session_url_id = batch.session_url_id AND work.url_id = $2
						    RETURNING work.session_url_id
						)
						SELECT count(*) FROM moved
					)SQL",
					std::move( work_bindings ) )
				.rows< std::int64_t >()
		};
		const auto moved_work_count { std::get< 0 >( moved_work.row( 0 ) ) };
		const bool finished { moved_count < 1000 && moved_work_count < 1000 };
		if ( finished )
		{
			db::DBBindings type_bindings {};
			type_bindings.bind( survivor );
			type_bindings.bind( loser );
			co_await transaction
				.query(
					//language=postgresql
					R"SQL(
						UPDATE
						    urls s
						SET url_type = l.url_type
						FROM urls l
						WHERE s.url_id = $1
						    AND l.url_id = $2
						    AND s.url_type = 'unknown'
						    AND l.url_type <> 'unknown'
					)SQL",
					std::move( type_bindings ) )
				.result();

			db::DBBindings time_bindings {};
			time_bindings.bind( survivor );
			time_bindings.bind( loser );
			co_await transaction
				.query(
					//language=postgresql
					R"SQL(
						INSERT INTO url_times (url_id, source_time)
						SELECT $1, source_time
						FROM url_times
						WHERE url_id = $2
						ON CONFLICT (url_id) DO UPDATE
						    SET source_time = EXCLUDED.source_time
						    WHERE EXCLUDED.source_time < url_times.source_time
					)SQL",
					std::move( time_bindings ) )
				.result();

			db::DBBindings post_bindings {};
			post_bindings.bind( survivor );
			post_bindings.bind( loser );
			co_await transaction
				.query(
					R"SQL(
						INSERT INTO url_post_times (url_id, posted_at)
						SELECT $1, times.posted_at
						FROM url_post_times AS times
						JOIN urls AS survivor ON survivor.url_id = $1 AND survivor.url_type = 'post'
						WHERE times.url_id = $2
						ON CONFLICT (url_id) DO UPDATE
						    SET posted_at = EXCLUDED.posted_at
						    WHERE EXCLUDED.posted_at < url_post_times.posted_at
					)SQL",
					std::move( post_bindings ) )
				.result();

			db::DBBindings referer_bindings {};
			referer_bindings.bind( survivor );
			referer_bindings.bind( loser );
			co_await transaction
				.query(
					R"SQL(
						WITH removed AS (
						    DELETE FROM url_referers
						    WHERE target_url_id = $2 OR referer_url_id = $2
						    RETURNING target_url_id, referer_url_id
						)
						INSERT INTO url_referers (target_url_id, referer_url_id)
						SELECT CASE WHEN target_url_id = $2 THEN $1 ELSE target_url_id END,
						       CASE WHEN referer_url_id = $2 THEN $1 ELSE referer_url_id END
						FROM removed
						WHERE target_url_id <> $1 AND referer_url_id <> $1
						ON CONFLICT (target_url_id) DO NOTHING
					)SQL",
					std::move( referer_bindings ) )
				.result();

			db::DBBindings delete_url {};
			delete_url.bind( loser );
			co_await transaction
					 .query(
						 //language=postgresql
						 R"SQL(
						DELETE FROM urls
						WHERE url_id = $1
					)SQL",
						 std::move( delete_url ) )
					 .result();
		}

		co_await transaction.commit();
		progress->batchCommitted( finished ? 1 : 0, static_cast< std::uint64_t >( moved_count ) );
		if ( finished ) co_return;
	}
}

//! A concurrent importer may create the canonical spelling between batches. Check
//! under a short write lock, merging that row too before claiming the sorted URL.
static runtime::Task< std::optional< UrlID > > saveCanonicalUrl(
	db::DBContext& db,
	const UrlID survivor,
	const std::string& url )
{
	auto transaction { co_await db.transaction() };
	co_await transaction
			 .query(
				 //language=postgresql
				 R"SQL(
				LOCK TABLE urls IN SHARE ROW EXCLUSIVE MODE
			)SQL" )
			 .result();
	db::DBBindings lookup {};
	lookup.bind( url );
	lookup.bind( survivor );
	const auto collision {
		co_await transaction
				 .query(
					 //language=postgresql
					 R"SQL(
					SELECT
					    url_id
					FROM urls
					WHERE url = $1
					    AND url_id <> $2
				)SQL",
					 std::move( lookup ) )
				 .rows< UrlID >()
	};
	if ( !collision.empty() )
	{
		const auto id { std::get< 0 >( collision.row( 0 ) ) };
		co_await transaction.commit();
		co_return id;
	}

	db::DBBindings update {};
	update.bind( survivor );
	update.bind( url );
	update.bind( helpers::extractDomain( url ) );
	co_await transaction
		.query(
			//language=postgresql
			R"SQL(
				WITH existing AS (
				    SELECT url_domain_id FROM url_domains WHERE url_domain = $3
				), saved AS (
				    INSERT INTO url_domains (url_domain)
				    SELECT $3 WHERE NOT EXISTS (SELECT 1 FROM existing)
				    ON CONFLICT (url_domain) DO UPDATE SET url_domain_id = url_domains.url_domain_id
				    RETURNING url_domain_id
				), domain AS (
				    SELECT url_domain_id FROM existing
				    UNION ALL
				    SELECT url_domain_id FROM saved
				)
				UPDATE
				    urls
				SET url = $2, url_domain_id = domain.url_domain_id
				FROM domain
				WHERE url_id = $1
				    AND (url <> $2 OR urls.url_domain_id <> domain.url_domain_id)
			)SQL",
			std::move( update ) )
		.result();
	co_await transaction.commit();
	co_return std::nullopt;
}

static constexpr std::int64_t url_normalization_page_size { 1024 };

static runtime::Task< Json::Value > deduplicateUrls(
	db::DBContext& db,
	std::shared_ptr< ParserRegistry > registry,
	std::shared_ptr< jobs::UrlDeduplicationProgress > progress )
{
	static std::atomic_bool active {};
	if ( active.exchange( true ) ) throw std::runtime_error( "URL deduplication is already running" );

	const auto release { folly::makeGuard( [] { active.store( false ); } ) };

	// Bound the scan to IDs present at startup; later imports are handled by a later run.
	const auto last{
		co_await db
				 .query(
					 //language=postgresql
					 R"SQL(
					SELECT
					    url_id
					FROM urls
					ORDER BY
					    url_id DESC
					LIMIT 1
				)SQL" )
				 .rows< UrlID >()
	};
	const UrlID upper { last.empty() ? 0 : std::get< 0 >( last.row( 0 ) ) };
	UrlID cursor {};
	std::map< std::string, UrlDeduplicationGroup > groups {};
	std::vector< helpers::CanonicalUrl > retypes {};
	std::uint64_t total {};
	std::uint64_t sorted {};
	std::uint64_t domain_only {};
	std::uint64_t invalid {};
	std::uint64_t planned_merges {};
	progress->setPhase(
		"sorting", std::format( "Reading and normalizing URLs in pages of {}", url_normalization_page_size ) );
	for ( ;; )
	{
		db::DBBindings bindings {};
		bindings.bind( cursor );
		bindings.bind( upper );
		bindings.bind( url_normalization_page_size );
		const auto rows {
			co_await db
				.query(
					//language=postgresql
					R"SQL(
						SELECT
						    url_id,
						    url,
						    url_type::text,
						    url_domain
						FROM urls JOIN url_domains USING (url_domain_id)
						WHERE url_id > $1
						    AND url_id <= $2
						ORDER BY
						    url_id
						LIMIT $3
					)SQL",
					std::move( bindings ) )
				.rows< UrlID, std::string, std::string, std::string >()
		};
		if ( rows.empty() ) break;

		const downloader::ScopedUrlChangeLogSuppression suppress_helper_logs;
		for ( const auto& [ id, url, type, domain ] : rows )
		{
			auto identified_e { helpers::identifyUrl( url, registry ) };
			cursor = id;
			++total;
			// Invalid legacy URLs stay as stored; new ones are rejected before reaching the table.
			if ( !identified_e.has_value() )
			{
				log::warn( "URL canonicalization: keeping an invalid URL at url_id {} unchanged", id );
				++invalid;
				continue;
			}

			auto& [ target, class_type ] { identified_e.value() };
			const bool typed { class_type != downloader::URLType::unknown };
			if ( typed && downloader::toString( class_type ) != type ) retypes.push_back( identified_e.value() );

			const bool rewritten { target != url };
			// Canonical spellings are unique, so unchanged rows can be found by URL during merging.
			if ( !rewritten && helpers::extractDomain( target ) == domain ) continue;
			if ( !rewritten ) ++domain_only;

			if ( rewritten && spdlog::should_log( spdlog::level::trace ) )
				log::trace( "URL canonicalization for url_id {} {} -> {}", id, url, target );
			++sorted;
			auto& group { groups[ target ] };
			if ( !group.ids.empty() ) ++planned_merges;

			group.ids.push_back( id );
			if ( type != "unknown" && id < group.preferred_type_id )
			{
				group.preferred_type_id = id;
				group.preferred_type = type;
			}
		}

		progress->scanned( total, sorted );
		log::trace(
			"URL deduplication: scanned {} URLs through url_id {}; {} URL rewrites, {} domain-only corrections, {} invalid",
			total,
			cursor,
			sorted - domain_only,
			domain_only,
			invalid );
	}

	log::info(
		"URL deduplication: scanned {} URLs; {} URL rewrites, {} domain-only corrections, {} invalid, {} merges planned",
		total,
		sorted - domain_only,
		domain_only,
		invalid,
		planned_merges );
	progress->planned( total, total - planned_merges, planned_merges );
	std::uint64_t merged {};
	for ( auto& [ url, group ] : groups )
	{
		if ( group.ids.size() == 1 )
		{
			progress->setPhase( "saving", "Saving canonical URLs in committed batches" );
			const auto collision { co_await saveCanonicalUrl( db, group.ids.front(), url ) };
			if ( !collision.has_value() ) continue;
		}

		progress->setPhase( "merging", "Merging URL groups; moving at most 1000 mappings per transaction" );
		const auto prepared {
			co_await prepareUrlSurvivor( db, group.ids.front(), url, group.preferred_type_id, group.preferred_type )
		};
		const auto survivor { prepared.survivor };
		const auto collision { prepared.collision };
		if ( collision.has_value() && std::ranges::find( group.ids, collision.value() ) == group.ids.end() )
		{
			group.ids.push_back( collision.value() );
			if ( collision.value() > upper ) ++total;

			++planned_merges;
			progress->planned( total, total - planned_merges, planned_merges );
		}

		std::ranges::sort( group.ids );
		for ( std::size_t index { 1 }; index < group.ids.size(); ++index )
		{
			co_await mergeUrlInChunks( db, survivor, group.ids[ index ], progress );
			++merged;
		}

		for ( ;; )
		{
			progress->setPhase( "saving", "Saving canonical URLs in committed batches" );
			const auto added { co_await saveCanonicalUrl( db, survivor, url ) };
			if ( !added.has_value() ) break;

			if ( added.value() < survivor )
				throw std::runtime_error( "A lower URL ID appeared during deduplication; rerun the job" );

			if ( added.value() > upper ) ++total;

			++planned_merges;
			progress->planned( total, total - planned_merges, planned_merges );
			co_await mergeUrlInChunks( db, survivor, added.value(), progress );
			++merged;
		}
	}

	// Types go on after merging so they land on each canonical URL's survivor.
	progress->setPhase( "typing", "Applying URL class types in committed batches" );
	for ( const auto batch : retypes | std::views::chunk( 1000 ) )
		co_await db::applyUrlTypes( db, std::span { batch.begin(), batch.end() } );

	log::info( "URL normalization: applied URL class types to {} URLs", retypes.size() );

	progress->committed( merged );
	log::info( "URL normalization: merged {} duplicate URLs", merged );
	Json::Value result;
	result[ "kind" ] = "url_deduplication";
	result[ "total_count" ] = static_cast< Json::UInt64 >( total );
	result[ "unique_count" ] = total - merged;
	result[ "merged_count" ] = static_cast< Json::UInt64 >( merged );
	result[ "sorted_count" ] = static_cast< Json::UInt64 >( sorted );
	result[ "invalid_count" ] = static_cast< Json::UInt64 >( invalid );
	result[ "retyped_count" ] = static_cast< Json::UInt64 >( retypes.size() );
	co_return result;
}

static JobTask deduplicateUrlsJob( db::DBContext& db, std::shared_ptr< ParserRegistry > registry )
{
	auto progress { std::make_shared< jobs::UrlDeduplicationProgress >() };
	co_await setJobProgress( progress );
	try
	{
		auto result { co_await folly::coro::co_withExecutor(
			getJobRuntime().executor(), deduplicateUrls( db, std::move( registry ), progress ) ) };
		co_await setJobResponse( std::move( result ) );
	}
	catch ( ... )
	{
		progress->setPhase( "failed", "URL deduplication failed; earlier batches remain saved. Rerun to continue" );
		throw;
	}
}

http::HTTPTask< http::JsonResult< QueuedJobResponse > > queueUrlDeduplication(
	db::DBContext& db,
	[[maybe_unused]] http::RequestContext context )
{
	const auto job { queueJob( deduplicateUrlsJob( db, helpers::urlClassRegistry() ), "Deduplicating URLs" ) };
	co_return http::JsonResponse< QueuedJobResponse > { { job->id() } };
}

} // namespace idhan::httpapi
