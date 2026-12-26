#include "records.hpp"

#include <folly/coro/Collect.h>
#include <folly/io/IOBuf.h>

#include <algorithm>
#include <cerrno>
#include <format>
#include <ranges>
#include <simdjson.h>
#include <span>
#include <unordered_map>
#include <unordered_set>

#include "apiAuth.hpp"
#include "caching/recordCaches.hpp"
#include "db/records.hpp"
#include "db/urlTypes.hpp"
#include "filesystem/recordFilePath.hpp"
#include "helpers.hpp"
#include "idValidation.hpp"
#include "idhan/SHA256.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/db/DBTransaction.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/io/IOUring.hpp"
#include "jsonBody.hpp"
#include "logging/log.hpp"
#include "recordValidator.hpp"
#include "splitTag.hpp"
#include "tagHelpers.hpp"
#include "urls/UrlDomain.hpp"
#include "urls/UrlNormalization.hpp"

namespace idhan::httpapi
{

[[nodiscard]] static std::expected< SHA256, http::Response > parseSha256Hex( const std::string_view text )
{
	constexpr std::size_t hex_length { SHA256::size() * 2 };
	if ( text.size() != hex_length )
		return std::unexpected(
			http::Response::error(
				400, std::format( "A sha256 is {} hex characters, got {}", hex_length, text.size() ) ) );

	const auto hash { SHA256::fromHex( text ) };
	if ( !hash )
		return std::unexpected( http::Response::error( 400, std::format( "Invalid sha256: {}", hash.error() ) ) );

	return *hash;
}

runtime::Task< std::optional< RecordID > > findRecord( const SHA256& sha256, db::DBContext& db )
{
	co_return co_await db::recordForHash( sha256, db );
}

runtime::Task< std::expected< RecordID, http::Response > > createRecord( const SHA256& sha256, db::DBContext& db )
{
	auto record { co_await db::ensureRecord( sha256, db ) };
	if ( !record ) co_return std::unexpected( http::Response::error( 500, record.error() ) );

	co_return *record;
}

runtime::Task< std::expected< RecordID, http::Response > > createRecord(
	const SHA256& sha256,
	db::DBTransaction& transaction )
{
	auto record { co_await db::ensureRecord( sha256, transaction ) };
	if ( !record ) co_return std::unexpected( http::Response::error( 500, record.error() ) );

	co_return *record;
}

static runtime::Task< std::vector< RecordID > > massCreateRecord(
	const std::vector< SHA256 >& sha256s,
	db::DBContext& db )
{
	if ( sha256s.empty() ) co_return {};

	std::vector< std::vector< std::byte > > raw {};
	raw.reserve( sha256s.size() );
	for ( const auto& sha256 : sha256s ) raw.emplace_back( sha256.data().begin(), sha256.data().end() );

	db::DBBindings bindings {};
	bindings.bind( raw );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					WITH requested AS (
					    SELECT DISTINCT sha256 FROM unnest($1) AS input(sha256)
					), existing AS (
					    SELECT record_id, sha256 FROM records JOIN requested USING (sha256)
					), saved AS (
					    INSERT INTO records (sha256)
					    SELECT sha256 FROM requested
					    WHERE NOT EXISTS (SELECT 1 FROM existing WHERE existing.sha256 = requested.sha256)
					    ORDER BY sha256
					    ON CONFLICT (sha256) DO UPDATE SET record_id = records.record_id
					    RETURNING record_id, sha256
					)
					SELECT record_id, sha256 FROM existing
					UNION ALL
					SELECT record_id, sha256 FROM saved
				)SQL",
				std::move( bindings ) )
			.rows< RecordID, std::span< const std::byte > >()
	};

	std::unordered_map< SHA256, RecordID > record_id_map {};
	for ( const auto& [ record_id, sha256_bytes ] : rows )
		record_id_map.emplace( SHA256::fromBuffer( sha256_bytes ), record_id );

	std::vector< RecordID > record_ids {};
	record_ids.reserve( sha256s.size() );
	for ( const auto& sha256 : sha256s )
	{
		const auto it { record_id_map.find( sha256 ) };
		if ( it == record_id_map.end() ) co_return {};
		record_ids.push_back( it->second );
	}

	caching::recordExistsCache().insertAll( record_ids );
	co_return record_ids;
}

// Keep one ID per input until the caller has separated the records.
static runtime::Task< std::expected< std::vector< TagID >, http::Response > > resolveRecordTags(
	std::span< std::vector< RecordTagInput > > sets,
	db::DBContext& db )
{
	std::size_t count {};
	for ( const auto& set : sets ) count += set.size();

	std::vector< TagID > ids;
	ids.reserve( count );

	std::vector< std::pair< std::string, std::string > > string_pairs;
	std::vector< std::size_t > string_indices;

	std::vector< runtime::Task< std::expected< TagID, http::Response > > > tasks;
	std::unordered_map< std::string, std::size_t > task_indices;
	std::vector< std::pair< std::size_t, std::size_t > > task_positions;

	for ( auto& tag : sets | std::views::join )
	{
		if ( const auto* id = std::get_if< TagID >( &tag ) )
		{
			if ( *id <= 0 ) co_return std::unexpected( http::Response::error( 400, "Tag IDs must be positive" ) );

			ids.push_back( *id );
			continue;
		}

		const auto index { ids.size() };
		ids.push_back( INVALID_TAG_ID );

		if ( const auto* text = std::get_if< std::string >( &tag ) )
		{
			string_indices.push_back( index );
			string_pairs.push_back( splitTag( *text ) );
			continue;
		}

		auto& [ tag_namespace, subtag ] = std::get< RecordTagObject >( tag );
		if ( auto* name = std::get_if< std::string >( &tag_namespace ) )
		{
			string_indices.push_back( index );
			string_pairs.emplace_back( std::move( *name ), std::move( subtag ) );
			continue;
		}

		const auto ns { std::get< NamespaceID >( tag_namespace ) };
		if ( ns <= 0 ) co_return std::unexpected( http::Response::error( 400, "Namespace IDs must be positive" ) );

		const auto [ task, inserted ] { task_indices.try_emplace( tag_cache::key( ns, subtag ), tasks.size() ) };
		if ( inserted ) tasks.push_back( createTag( ns, std::move( subtag ), db ) );
		task_positions.emplace_back( index, task->second );
	}

	if ( !string_pairs.empty() )
	{
		auto batch_ids { co_await createTagsFromPairs( std::move( string_pairs ), db ) };
		if ( !batch_ids ) co_return std::unexpected( std::move( batch_ids.error() ) );

		for ( std::size_t k = 0; k < string_indices.size(); ++k ) ids[ string_indices[ k ] ] = ( *batch_ids )[ k ];
	}

	if ( !tasks.empty() )
	{
		auto results { co_await folly::coro::collectAllRange( std::move( tasks ) ) };
		for ( const auto& [ index, task ] : task_positions )
		{
			auto& result { results[ task ] };
			if ( !result ) co_return std::unexpected( std::move( result.error() ) );
			if ( *result <= 0 )
				co_return std::unexpected(
					http::Response::error(
						400, std::format( "Tag ID was not valid. Must be tag_id > 0; Was {}", *result ) ) );

			ids[ index ] = *result;
		}
	}

	co_return ids;
}

static runtime::Task<> removeTagMappings(
	const RecordID record_id,
	std::vector< TagID > tag_ids,
	const TagDomainID tag_domain_id,
	db::DBContext& db )
{
	if ( tag_ids.empty() ) co_return;

	db::DBBindings bindings {};
	bindings.bind( record_id );
	bindings.bind( tag_ids );
	bindings.bind( tag_domain_id );

	co_await db::writeTagMappings(
		db,
		//language=postgresql
		R"SQL(
				DELETE FROM tag_mappings
				WHERE record_id = $1
				    AND tag_id = ANY ($2)
				    AND tag_domain_id = $3
			)SQL",
		std::move( bindings ) );
}

static runtime::Task< std::expected< void, http::Response > > addTagsToRecord(
	const RecordID record_id,
	std::vector< TagID > tag_ids,
	const TagDomainID tag_domain_id,
	db::DBContext& db )
{
	try
	{
		co_await db::addRecordTagMappings( db, record_id, tag_ids, tag_domain_id );
	}
	catch ( const std::exception& e )
	{
		co_return std::unexpected( http::Response::error( 500, std::format( "Error adding tags: {}", e.what() ) ) );
	}

	co_return {};
}

static runtime::Task< std::expected< void, http::Response > > addTagsToRecords(
	AddRecordTagsBody& request,
	const std::vector< TagID >& shared_tags,
	const TagDomainID tag_domain_id,
	db::DBContext& db )
{
	std::vector< TagID > resolved;
	std::vector< std::span< const TagID > > per_record;
	if ( request.sets )
	{
		per_record.reserve( request.records.size() );
		if ( const auto* sets = std::get_if< NumericTagSets >( &*request.sets ) )
		{
			for ( const auto& ids : *sets ) per_record.emplace_back( ids );
		}
		else
		{
			auto& mixed { std::get< MixedTagSets >( *request.sets ) };
			auto ids { co_await resolveRecordTags( mixed, db ) };
			if ( !ids ) co_return std::unexpected( std::move( ids.error() ) );

			resolved = std::move( *ids );
			std::span< const TagID > remaining { resolved };
			for ( const auto& set : mixed )
			{
				per_record.push_back( remaining.first( set.size() ) );
				remaining = remaining.subspan( set.size() );
			}
		}
	}

	std::vector< RecordID > record_ids;
	if ( !shared_tags.empty() )
		record_ids = request.records;
	else
	{
		for ( const auto& [ record_id, tags ] : std::views::zip( request.records, per_record ) )
		{
			if ( !tags.empty() ) record_ids.push_back( record_id );
		}
	}

	if ( record_ids.empty() ) co_return {};
	deduplicateIds( record_ids );

	try
	{
		db::DBBindings lookup {};
		lookup.bind( record_ids );
		lookup.bind( tag_domain_id );
		const auto existing {
			co_await db
				.query(
					//language=postgresql
					R"SQL(
						SELECT tag_id, record_id
						FROM tag_mappings
						WHERE record_id = ANY($1) AND tag_domain_id = $2
					)SQL",
					std::move( lookup ) )
				.rows< TagID, RecordID >()
		};

		std::unordered_map< RecordID, std::unordered_set< TagID > > known_tags;
		for ( const auto& [ tag_id, record_id ] : existing ) known_tags[ record_id ].insert( tag_id );

		std::vector< RecordID > flat_record_ids;
		std::vector< TagID > flat_tag_ids;
		const auto append_missing = [ & ]( const RecordID record_id, std::span< const TagID > tags )
		{
			if ( tags.empty() ) return;

			auto& known { known_tags[ record_id ] };
			for ( const auto tag_id : tags )
			{
				// Include queued mappings so repeated records and overlapping sets are filtered too.
				if ( !known.insert( tag_id ).second ) continue;

				flat_record_ids.push_back( record_id );
				flat_tag_ids.push_back( tag_id );
			}
		};

		for ( const auto record_id : record_ids ) append_missing( record_id, shared_tags );
		for ( const auto& [ record_id, tags ] : std::views::zip( request.records, per_record ) )
			append_missing( record_id, tags );

		if ( flat_tag_ids.empty() ) co_return {};

		db::DBBindings bindings {};
		bindings.bind( flat_record_ids );
		bindings.bind( flat_tag_ids );
		bindings.bind( tag_domain_id );
		co_await db::writeTagMappings(
			db,
			//language=postgresql
			R"SQL(
					INSERT INTO tag_mappings (record_id, tag_id, tag_domain_id)
					SELECT record_id, tag_id, $3
					FROM UNNEST($1, $2) AS pairs (record_id, tag_id)
					ON CONFLICT DO NOTHING
				)SQL",
			std::move( bindings ) );
	}
	catch ( const std::exception& e )
	{
		co_return std::unexpected( http::Response::error( 500, std::format( "Error adding tags: {}", e.what() ) ) );
	}

	co_return {};
}

static runtime::Task< std::expected< NoteID, http::Response > > findOrCreateNote( std::string text, db::DBContext& db )
{
	db::DBBindings bindings {};
	bindings.bind( text );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					WITH existing AS (
					    SELECT note_id FROM notes WHERE note = $1
					), saved AS (
					    INSERT INTO notes (note)
					    SELECT $1 WHERE NOT EXISTS (SELECT 1 FROM existing)
					    ON CONFLICT (note) DO UPDATE SET note_id = notes.note_id
					    RETURNING note_id
					)
					SELECT note_id FROM existing
					UNION ALL
					SELECT note_id FROM saved
				)SQL",
				std::move( bindings ) )
			.rows< NoteID >()
	};

	if ( rows.empty() ) co_return std::unexpected( http::Response::error( 500, "Failed to create or find note" ) );

	co_return std::get< 0 >( rows.row( 0 ) );
}

static runtime::Task< http::JsonResponse< std::vector< RecordNoteResponse > > > recordNotesResponse(
	const RecordID record_id,
	db::DBContext& db )
{
	db::DBBindings bindings {};
	bindings.bind( record_id );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    note,
					    note_id
					FROM record_notes
					    JOIN notes USING (note_id)
					WHERE record_id = $1
				)SQL",
				std::move( bindings ) )
			.rows< std::string, NoteID >()
	};

	std::vector< RecordNoteResponse > response;
	response.reserve( rows.size() );
	for ( const auto& [ note, note_id ] : rows ) response.push_back( { note_id, note } );

	co_return http::JsonResponse< std::vector< RecordNoteResponse > > { std::move( response ) };
}

http::HTTPTask< http::JsonResult< std::vector< RecordNoteResponse > > > getNotes(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };
	co_return co_await recordNotesResponse( record_id, db );
}

http::HTTPTask< http::JsonResult< std::vector< RecordNoteResponse > > > addNote(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };

	const auto content_type { context.message().getHeaders().getSingleOrEmpty( "Content-Type" ) };
	if ( !content_type.empty() && !content_type.starts_with( "text/plain" ) )
		co_return http::Response::error( 400, "Content type must be text/plain" );

	auto text { readRequestBody( context ) };
	if ( !text ) co_return std::move( text.error() );

	auto note_id { co_await findOrCreateNote( *text, db ) };
	if ( !note_id ) co_return std::move( note_id.error() );

	db::DBBindings bindings {};
	bindings.bind( record_id );
	bindings.bind( *note_id );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
				INSERT INTO record_notes (record_id, note_id)
				    VALUES ($1, $2)
				ON CONFLICT
				    DO NOTHING
			)SQL",
			std::move( bindings ) )
		.result();

	co_return co_await recordNotesResponse( record_id, db );
}

http::HTTPTask< http::JsonResult< std::vector< RecordNoteResponse > > > removeNote(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };
	const auto note_id_e { context.parameters().scalar< NoteID >( "note_id" ) };
	if ( !note_id_e ) co_return http::Response::error( 400, note_id_e.error().message );

	db::DBBindings bindings {};
	bindings.bind( record_id );
	bindings.bind( *note_id_e );
	co_await db
			 .query(
				 //language=postgresql
				 R"SQL(
				DELETE FROM record_notes
				WHERE record_id = $1
				    AND note_id = $2
			)SQL",
				 std::move( bindings ) )
			 .result();

	co_return co_await recordNotesResponse( record_id, db );
}

http::HTTPTask< http::JsonResult< std::vector< RecordAnnotationResponse > > > getAnnotations(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };

	db::DBBindings bindings {};
	bindings.bind( record_id );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    url,
					    top_left_x,
					    top_left_y,
					    width,
					    height,
					    text
					FROM file_annotations
					    LEFT JOIN urls USING (url_id)
					WHERE record_id = $1
					ORDER BY
					    url_id, top_left_y, top_left_x
				)SQL",
				std::move( bindings ) )
			.rows< std::optional< std::string >, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::string >()
	};

	std::vector< RecordAnnotationResponse > response;
	response.reserve( rows.size() );
	for ( const auto& [ post_url, x, y, width, height, text ] : rows )
		response.push_back( { post_url, x, y, width, height, text } );

	co_return http::JsonResponse< std::vector< RecordAnnotationResponse > > { std::move( response ) };
}

http::HTTPTask< http::JsonResult< std::vector< std::string > > > fetchUrls(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };

	db::DBBindings bindings {};
	bindings.bind( record_id );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    url
					FROM url_mappings
					    JOIN urls USING (url_id)
					WHERE record_id = $1
					ORDER BY
					    url
				)SQL",
				std::move( bindings ) )
			.rows< std::string >()
	};

	std::vector< std::string > response;
	response.reserve( rows.size() );
	for ( const auto& [ url ] : rows ) response.push_back( url );

	co_return http::JsonResponse< std::vector< std::string > > { std::move( response ) };
}

runtime::Task<> mapRecordUrls(
	db::DBContext& db,
	const RecordID record_id,
	const std::vector< helpers::CanonicalUrl >& identified )
{
	const std::vector< RecordID > record_ids { record_id };
	co_await mapRecordUrls( db, record_ids, identified );
}

runtime::Task<> mapRecordUrls(
	db::DBContext& db,
	const std::vector< RecordID >& record_ids,
	const std::vector< helpers::CanonicalUrl >& identified )
{
	if ( identified.empty() ) co_return;

	std::vector< std::string > urls {};
	std::vector< std::string > domains {};
	urls.reserve( identified.size() );
	domains.reserve( identified.size() );
	for ( const auto& [ url, type ] : identified )
	{
		urls.push_back( url );
		domains.push_back( idhan::helpers::extractDomain( url ) );
	}

	db::DBBindings bindings {};
	bindings.bind( urls );
	bindings.bind( domains );
	bindings.bind( record_ids );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
				-- $1: URLs; $2: matching domains; $3: records to map the URLs to.
				-- Filter existing keys before each insert so repeated imports do not consume serial IDs.
				WITH submitted AS (SELECT DISTINCT url, domain
				                   FROM unnest($1, $2) AS pairs(url, domain)),
				     requested_domains AS (SELECT DISTINCT domain AS url_domain
				                           FROM submitted),
				     existing_domains AS (SELECT url_domain_id, url_domain
				                          FROM url_domains
				                                   JOIN requested_domains USING (url_domain)),
				     saved_domains AS (
				         INSERT INTO url_domains (url_domain)
				             SELECT url_domain
				             FROM requested_domains
				             WHERE NOT EXISTS (SELECT 1 FROM existing_domains e WHERE e.url_domain = requested_domains.url_domain)
				             ORDER BY url_domain
				             ON CONFLICT (url_domain) DO UPDATE SET url_domain_id = url_domains.url_domain_id
				             RETURNING url_domain_id, url_domain),
				     domains AS (SELECT url_domain_id, url_domain
				                 FROM existing_domains
				                 UNION ALL
				                 SELECT url_domain_id, url_domain
				                 FROM saved_domains),
				     existing_urls AS (SELECT url_id, url
				                       FROM urls
				                                JOIN submitted USING (url)),
				     saved_urls AS (
				         INSERT INTO urls (url, url_domain_id)
				             SELECT s.url, d.url_domain_id
				             FROM submitted s
				                      JOIN domains d ON d.url_domain = s.domain
				             WHERE NOT EXISTS (SELECT 1 FROM existing_urls e WHERE e.url = s.url)
				             ORDER BY s.url
				             ON CONFLICT (url) DO UPDATE SET url_id = urls.url_id
				             RETURNING url_id),
				     resolved AS (SELECT url_id
				                  FROM existing_urls
				                  UNION ALL
				                  SELECT url_id
				                  FROM saved_urls)
				INSERT
				INTO url_mappings (url_id, record_id)
				SELECT url_id, records.record_id
				FROM resolved
				         CROSS JOIN unnest($3::bigint[]) AS records(record_id)
				ON CONFLICT DO NOTHING;
			)SQL",
			std::move( bindings ) )
		.result();

	co_await db::applyUrlTypes( db, identified );
}

http::HTTPTask< http::JsonResult< RecordUrlsAddedResponse > > addUrls( db::DBContext& db, http::RequestContext context )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };

	auto body_e { readValidatedJsonBody( context ) };
	if ( !body_e ) co_return std::move( body_e.error() );

	simdjson::dom::parser parser;
	simdjson::dom::array urls_array {};
	try
	{
		const simdjson::dom::element root { parser.parse( body_e->data(), body_e->size() ) };
		if ( !root.is_object() )
			co_return http::Response::error( 400, "Invalid json object. Expected object as root item" );
		if ( root[ "urls" ].get( urls_array ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "No urls array in json" );
	}
	catch ( const simdjson::simdjson_error& e )
	{
		co_return http::Response::error( 400, e.what() );
	}

	if ( urls_array.size() == 0 ) co_return http::JsonResponse< RecordUrlsAddedResponse > {};

	std::vector< std::string > submitted {};
	submitted.reserve( urls_array.size() );
	for ( const simdjson::dom::element item : urls_array )
	{
		std::string_view url {};
		if ( item.get_string().get( url ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid item in urls array: Expected string" );
		submitted.emplace_back( url );
	}

	auto urls_e { co_await idhan::helpers::identifyUrls( std::move( submitted ) ) };
	if ( !urls_e.has_value() )
	{
		const auto& error { urls_e.error() };
		co_return http::Response::error( idhan::helpers::httpStatus( error ), error.message );
	}

	auto& urls { urls_e.value() };
	co_await mapRecordUrls( db, record_id, urls );

	co_return http::JsonResponse< RecordUrlsAddedResponse > {};
}

http::HTTPTask< std::variant< http::EmptyResponse< 200 >, http::Response > > removeUrls(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };

	auto body_e { readValidatedJsonBody( context ) };
	if ( !body_e ) co_return std::move( body_e.error() );

	simdjson::dom::parser parser;
	simdjson::dom::array urls_array {};
	try
	{
		const simdjson::dom::element root { parser.parse( body_e->data(), body_e->size() ) };
		if ( !root.is_object() )
			co_return http::Response::error( 400, "Invalid json object. Expected object as root item" );
		if ( root[ "urls" ].get( urls_array ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "No urls array in json" );
	}
	catch ( const simdjson::simdjson_error& e )
	{
		co_return http::Response::error( 400, e.what() );
	}

	std::vector< std::string > urls {};
	urls.reserve( urls_array.size() );
	for ( const simdjson::dom::element item : urls_array )
	{
		std::string_view url {};
		if ( item.get_string().get( url ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid item in urls array: Expected string" );
		urls.emplace_back( url );
	}

	auto spellings_e { co_await idhan::helpers::urlSpellings( std::move( urls ) ) };
	if ( !spellings_e.has_value() )
	{
		const auto& error { spellings_e.error() };
		co_return http::Response::error( idhan::helpers::httpStatus( error ), error.message );
	}

	db::DBBindings bindings {};
	bindings.bind( spellings_e.value() );
	bindings.bind( record_id );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
				DELETE FROM url_mappings um USING urls u
				WHERE u.url = ANY ($1)
				    AND um.url_id = u.url_id
				    AND um.record_id = $2
			)SQL",
			std::move( bindings ) )
		.result();

	co_return http::EmptyResponse< 200 > {};
}

static http::HTTPTask< http::JsonResult< std::vector< RecordDomainTagsResponse > > > recordDomainTagGroups(
	db::DBContext& db,
	const RecordID record_id,
	std::string sql )
{
	db::DBBindings bindings {};
	bindings.bind( record_id );
	const auto rows { co_await db.query( std::move( sql ), std::move( bindings ) ).rows< TagDomainID, TagID >() };

	std::unordered_map< TagDomainID, std::vector< TagID > > domain_map;
	for ( const auto& [ domain_id, tag_id ] : rows ) domain_map[ domain_id ].push_back( tag_id );

	std::vector< RecordDomainTagsResponse > groups;
	groups.reserve( domain_map.size() );
	for ( auto& [ domain_id, tag_ids ] : domain_map ) groups.push_back( { domain_id, std::move( tag_ids ) } );

	co_return http::JsonResponse< std::vector< RecordDomainTagsResponse > > { std::move( groups ) };
}

http::HTTPTask< http::JsonResult< std::vector< RecordDomainTagsResponse > > > listTags(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };
	co_return co_await recordDomainTagGroups(
		db,
		record_id,
		//language=postgresql
		R"SQL(
			SELECT tag_domain_id, tag_id
			FROM tag_mappings
			WHERE record_id = $1
		)SQL" );
}

http::HTTPTask< http::JsonResult< std::vector< RecordDomainTagsResponse > > > listActiveTags(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };
	co_return co_await recordDomainTagGroups(
		db,
		record_id,
		//language=postgresql
		R"SQL(
			SELECT DISTINCT tag_domain_id, tag_id
			FROM active_tag_mappings_final
			WHERE record_id = $1
		)SQL" );
}

http::HTTPTask< http::JsonResult< std::vector< RecordTagProvenanceResponse > > > listActiveTagsVerbose(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };

	db::DBBindings bindings {};
	bindings.bind( record_id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT * FROM tag_provenance($1)
				)SQL",
				std::move( bindings ) )
			.rows< TagID, TagDomainID, std::optional< TagID >, std::optional< TagID > >()
	};

	struct TagProvenance
	{
		bool is_explicit;
		std::vector< TagID > aliased_from;
		std::vector< TagID > inherited_from;

		TagProvenance() : is_explicit( false ), aliased_from(), inherited_from() {}
	};

	std::unordered_map< TagDomainID, std::unordered_map< TagID, TagProvenance > > provenance_map;

	for ( const auto& [ effective_tag_id, tag_domain_id, original_tag_id, origin_id ] : rows )
	{
		auto& prov { provenance_map[ tag_domain_id ][ effective_tag_id ] };

		if ( origin_id && *origin_id != 0 )
			prov.inherited_from.push_back( *origin_id );
		else if ( original_tag_id && *original_tag_id != 0 )
		{
			if ( *original_tag_id == effective_tag_id )
				prov.is_explicit = true;
			else
				prov.aliased_from.push_back( *original_tag_id );
		}
	}

	std::vector< RecordTagProvenanceResponse > response;
	for ( auto& [ domain_id, tag_map ] : provenance_map )
		for ( auto& [ tag_id, provenance ] : tag_map )
			response.push_back(
				{ tag_id,
				  domain_id,
				  provenance.is_explicit,
				  std::move( provenance.aliased_from ),
				  std::move( provenance.inherited_from ) } );

	co_return http::JsonResponse< std::vector< RecordTagProvenanceResponse > > { std::move( response ) };
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > addTags(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< AddTagsQuery > query,
	http::JsonBody< std::vector< RecordTagInput > > body )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };

	auto tag_ids { co_await resolveRecordTags( std::span { &body.value, 1 }, db ) };
	if ( !tag_ids ) co_return std::move( tag_ids.error() );

	deduplicateIds( *tag_ids );
	auto result { co_await addTagsToRecord( record_id, std::move( *tag_ids ), query.value.tag_domain_id, db ) };
	if ( !result ) co_return std::move( result.error() );

	co_return http::JsonResponse< TagUpdateResponse > {};
}

http::HTTPTask< http::JsonResult< std::variant< TagUpdateResponse, TagUpdateStatusResponse > > > removeTags(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< RemoveTagsQuery > query )
{
	const auto record_id { *context.parameters().scalar< RecordID >( "record_id" ) };

	auto body_e { readValidatedJsonBody( context ) };
	if ( !body_e ) co_return std::move( body_e.error() );

	simdjson::dom::parser parser;
	simdjson::dom::array array {};
	try
	{
		if ( parser.parse( body_e->data(), body_e->size() ).get( array ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid json: Expected array of tag_ids" );
	}
	catch ( const simdjson::simdjson_error& e )
	{
		co_return http::Response::error( 400, e.what() );
	}

	std::vector< TagID > tag_ids {};
	tag_ids.reserve( array.size() );
	for ( const simdjson::dom::element item : array )
	{
		auto id { parsePositiveId< TagID >( item, "tag_id" ) };
		if ( !id ) co_return std::move( id.error() );

		tag_ids.push_back( *id );
	}

	if ( tag_ids.empty() )
		co_return http::JsonResponse< std::variant< TagUpdateResponse, TagUpdateStatusResponse > > {
			TagUpdateResponse {}
		};

	try
	{
		co_await removeTagMappings( record_id, std::move( tag_ids ), query.value.tag_domain_id, db );
	}
	catch ( const std::exception& e )
	{
		co_return http::Response::error( 500, std::format( "Error removing tags: {}", e.what() ) );
	}

	co_return http::JsonResponse< std::variant< TagUpdateResponse, TagUpdateStatusResponse > > {
		TagUpdateStatusResponse {}
	};
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > addMultipleTags(
	db::DBContext& db,
	http::Query< RecordTagDomainQuery > query,
	http::JsonBody< AddRecordTagsBody > body )
{
	const auto tag_domain_id { query.value.tag_domain_id };
	auto& request { body.value };
	if ( request.records.empty() ) co_return http::Response::error( 400, "records must not be empty" );

	for ( const auto record_id : request.records )
	{
		if ( record_id <= 0 ) co_return http::Response::error( 400, "Record IDs must be positive" );
	}

	if ( request.sets.has_value() )
	{
		if ( std::visit( std::ranges::size, *request.sets ) != request.records.size() )
			co_return http::Response::error( 400, "Number of sets must match number of records" );

		// Reject invalid numeric sets before applying any shared tags.
		if ( const auto* sets = std::get_if< NumericTagSets >( &*request.sets ) )
		{
			if ( std::ranges::any_of( *sets | std::views::join, []( TagID id ) { return id <= 0; } ) )
				co_return http::Response::error( 400, "Tag IDs must be positive" );
		}
	}

	const auto domain { co_await findTagDomain( tag_domain_id, db ) };
	if ( !domain.has_value() ) co_return http::Response::error( 400, "Invalid tag domain ID" );

	auto validation_e { co_await validateRecordIds( request.records, db ) };
	if ( !validation_e.has_value() ) co_return std::move( validation_e.error() );

	std::vector< TagID > shared_tags;
	if ( request.tags.has_value() )
	{
		if ( auto* numeric = std::get_if< std::vector< TagID > >( &*request.tags ) )
			shared_tags = std::move( *numeric );
		else
		{
			auto& tags { std::get< std::vector< RecordTagInput > >( *request.tags ) };
			auto resolved { co_await resolveRecordTags( std::span { &tags, 1 }, db ) };
			if ( !resolved ) co_return std::move( resolved.error() );
			shared_tags = std::move( *resolved );
		}

		if ( std::ranges::any_of( shared_tags, []( TagID id ) { return id <= 0; } ) )
			co_return http::Response::error( 400, "Tag IDs must be positive" );
	}

	auto result { co_await addTagsToRecords( request, shared_tags, tag_domain_id, db ) };
	if ( !result ) co_return std::move( result.error() );

	co_return http::JsonResponse< TagUpdateResponse > {};
}

http::HTTPTask< http::JsonResult< TagUpdateStatusResponse > > removeMultipleTags(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< RemoveMultipleTagsQuery > query )
{
	const auto tag_domain_id { query.value.tag_domain_id };

	auto body_e { readValidatedJsonBody( context ) };
	if ( !body_e ) co_return std::move( body_e.error() );

	simdjson::dom::parser parser;
	simdjson::dom::object root {};
	simdjson::dom::array records_array {}, sets_array {};
	try
	{
		if ( parser.parse( body_e->data(), body_e->size() ).get( root ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid json object. Expected object as root item" );
		if ( root[ "records" ].get( records_array ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid json: Array of ids called 'records' must be present." );
		if ( root[ "sets" ].get( sets_array ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid json: Array of tag sets called 'sets' must be present." );
	}
	catch ( const simdjson::simdjson_error& e )
	{
		co_return http::Response::error( 400, e.what() );
	}

	if ( records_array.size() == 0 ) co_return http::Response::error( 400, "records must not be empty" );

	if ( sets_array.size() != records_array.size() )
		co_return http::Response::error(
			400,
			std::format(
				"Sets vs Records size mismatch. Number of sets must match number of records. Got {} expected {}",
				sets_array.size(),
				records_array.size() ) );

	std::vector< RecordID > record_ids {};
	record_ids.reserve( records_array.size() );
	for ( const simdjson::dom::element item : records_array )
	{
		auto id { parsePositiveId< RecordID >( item, "record_id" ) };
		if ( !id ) co_return std::move( id.error() );

		record_ids.push_back( *id );
	}

	std::vector< RecordID > flat_record_ids {};
	std::vector< TagID > flat_tag_ids {};
	std::size_t record_index {};
	for ( const simdjson::dom::element set_item : sets_array )
	{
		simdjson::dom::array set_array {};
		if ( set_item.get_array().get( set_array ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid json: Each set must be an array of tag_ids" );

		const auto record_id { record_ids[ record_index++ ] };
		for ( const simdjson::dom::element item : set_array )
		{
			auto id { parsePositiveId< TagID >( item, "tag_id" ) };
			if ( !id ) co_return std::move( id.error() );

			flat_record_ids.push_back( record_id );
			flat_tag_ids.push_back( *id );
		}
	}

	if ( flat_record_ids.empty() ) co_return http::JsonResponse< TagUpdateStatusResponse > {};

	try
	{
		db::DBBindings bindings {};
		bindings.bind( flat_record_ids );
		bindings.bind( flat_tag_ids );
		bindings.bind( tag_domain_id );
		co_await db::writeTagMappings(
			db,
			//language=postgresql
			R"SQL(
					DELETE FROM tag_mappings AS m
					USING UNNEST($1, $2) AS pairs (record_id, tag_id)
					WHERE m.tag_domain_id = $3
					    AND m.record_id = pairs.record_id
					    AND m.tag_id = pairs.tag_id
				)SQL",
			std::move( bindings ) );
	}
	catch ( const std::exception& e )
	{
		co_return http::Response::error( 500, std::format( "Error removing tags: {}", e.what() ) );
	}

	co_return http::JsonResponse< TagUpdateStatusResponse > {};
}

http::HTTPTask< http::JsonResult< CreatedRecordResponse > > createRecord(
	db::DBContext& db,
	http::RequestContext context )
{
	auto body_e { readValidatedJsonBody( context ) };
	if ( !body_e ) co_return std::move( body_e.error() );

	simdjson::dom::parser parser;
	simdjson::dom::object root {};
	try
	{
		if ( parser.parse( body_e->data(), body_e->size() ).get( root ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid json object. Expected object as root item" );
	}
	catch ( const simdjson::simdjson_error& e )
	{
		co_return http::Response::error( 400, e.what() );
	}

	simdjson::dom::array hash_array {};
	if ( root[ "sha256" ].get( hash_array ) == simdjson::SUCCESS )
	{
		std::vector< SHA256 > hashes_order {};
		std::unordered_set< SHA256 > unique_hashes {};

		for ( const simdjson::dom::element item : hash_array )
		{
			std::string_view text {};
			if ( item.get_string().get( text ) != simdjson::SUCCESS )
				co_return http::Response::error( 400, "Json value in array must be a string" );

			auto hash { parseSha256Hex( text ) };
			if ( !hash ) co_return std::move( hash.error() );

			hashes_order.push_back( *hash );
			unique_hashes.insert( *hash );
		}

		const std::vector< SHA256 > hashes_vec { unique_hashes.begin(), unique_hashes.end() };
		const auto record_ids { co_await massCreateRecord( hashes_vec, db ) };

		std::unordered_map< SHA256, RecordID > record_id_map {};
		for ( std::size_t i = 0; i < hashes_vec.size(); ++i ) record_id_map.emplace( hashes_vec[ i ], record_ids[ i ] );

		if ( hashes_order.size() != record_id_map.size() )
			log::warn(
				"Create records endpoint got {} hashes but only {} were unique, This impacts performance, Only "
				"submit unique hashes",
				hashes_order.size(),
				record_id_map.size() );

		std::vector< RecordID > response;
		response.reserve( hashes_order.size() );
		for ( const auto& hash : hashes_order ) response.push_back( record_id_map.at( hash ) );

		co_return http::JsonResponse< CreatedRecordResponse > { std::move( response ) };
	}

	std::string_view hash_text {};
	if ( root[ "sha256" ].get( hash_text ) == simdjson::SUCCESS )
	{
		auto hash { parseSha256Hex( hash_text ) };
		if ( !hash ) co_return std::move( hash.error() );

		auto record_id { co_await createRecord( *hash, db ) };
		if ( !record_id ) co_return std::move( record_id.error() );

		co_return http::JsonResponse< CreatedRecordResponse > { RecordIdResponse { *record_id } };
	}

	co_return http::Response::error( 400, "Invalid json: 'sha256' must be a hex string or an array of hex strings" );
}

static std::expected< std::vector< std::vector< std::byte > >, http::Response > parseRecordHashes(
	const StoredRecordsBody& body )
{
	std::vector< std::vector< std::byte > > hashes;
	hashes.reserve( body.sha256.size() );
	for ( const auto& text : body.sha256 )
	{
		auto hash = parseSha256Hex( text );
		if ( !hash ) return std::unexpected( std::move( hash.error() ) );
		const auto& bytes = hash->data();
		hashes.emplace_back( bytes.begin(), bytes.end() );
	}

	return hashes;
}

http::HTTPTask< http::JsonResult< std::vector< RecordID > > > lookupRecords(
	db::DBContext& db,
	http::JsonBody< StoredRecordsBody > body )
{
	auto parsed = parseRecordHashes( body.value );
	if ( !parsed ) co_return std::move( parsed.error() );
	const auto& hashes = *parsed;
	std::vector< RecordID > ids( hashes.size(), 0 );
	if ( hashes.empty() ) co_return http::JsonResponse< std::vector< RecordID > > { std::move( ids ) };

	db::DBBindings bindings;
	bindings.bind( hashes );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
				SELECT r.record_id, input.ord
				FROM unnest($1::bytea[]) WITH ORDINALITY AS input(sha256, ord)
				JOIN records r USING (sha256)
			)SQL",
				std::move( bindings ) )
			.rows< RecordID, std::int64_t >()
	};
	for ( const auto& [ id, ord ] : rows ) ids[ static_cast< std::size_t >( ord ) - 1 ] = id;
	co_return http::JsonResponse< std::vector< RecordID > > { std::move( ids ) };
}

http::HTTPTask< http::JsonResult< std::vector< RecordID > > > storedRecords(
	db::DBContext& db,
	http::JsonBody< StoredRecordsBody > body )
{
	auto parsed = parseRecordHashes( body.value );
	if ( !parsed ) co_return std::move( parsed.error() );
	const auto& hashes = *parsed;
	std::vector< RecordID > ids( hashes.size(), 0 );
	if ( hashes.empty() ) co_return http::JsonResponse< std::vector< RecordID > > { std::move( ids ) };

	// Avoid filesystem lookups for unknown hashes and metadata-only records.
	db::DBBindings bindings;
	bindings.bind( hashes );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT r.record_id, input.ord
					FROM unnest($1::bytea[]) WITH ORDINALITY AS input(sha256, ord)
					JOIN records r USING (sha256)
					JOIN file_info fi ON fi.record_id = r.record_id
					WHERE fi.cluster_id IS NOT NULL
				)SQL",
				std::move( bindings ) )
			.rows< RecordID, std::int64_t >()
	};

	for ( const auto& [ id, ord ] : rows )
	{
		auto file = co_await filesystem::findPresentRecordFilePath( db, id, filesystem::MissingRecordPolicy::keep );
		if ( !file ) co_return http::Response::error( 503, file.error() );
		if ( !*file ) continue;

		(void)co_await ( **file ).close();
		ids[ static_cast< std::size_t >( ord ) - 1 ] = id;
	}
	co_return http::JsonResponse< std::vector< RecordID > > { std::move( ids ) };
}

http::HTTPTask< http::JsonResult< RecordHashSearchResponse > > searchHash(
	db::DBContext& db,
	http::Query< SearchHashQuery > query )
{
	auto hash { parseSha256Hex( query.value.sha256 ) };
	if ( !hash ) co_return std::move( hash.error() );

	const auto record_id { co_await findRecord( *hash, db ) };

	co_return http::JsonResponse< RecordHashSearchResponse > {
		{ record_id.has_value(), http::possiblyMissing< RecordID > { record_id } }
	};
}

http::HTTPTask< http::JsonResult< RecordIdResponse > > getRandomActiveRecord(
	db::DBContext& db,
	[[maybe_unused]] http::RequestContext context )
{
	const auto rows {
		co_await db
				 .query(
					 //language=postgresql
					 R"SQL(
					SELECT
					    record_id
					FROM file_info
					WHERE mime_id IS NOT NULL
					ORDER BY
					    RANDOM()
					LIMIT 1
				)SQL" )
				 .rows< RecordID >()
	};

	if ( rows.empty() ) co_return http::Response::error( 404, "No active records found" );

	co_return http::JsonResponse< RecordIdResponse > { { std::get< 0 >( rows.row( 0 ) ) } };
}

http::HTTPTask< http::JsonResult< RecordFileDeletedResponse > > deleteRecordFile(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto record_id_e { context.parameters().scalar< RecordID >( "record_id" ) };
	if ( !record_id_e.has_value() ) co_return http::Response::error( 400, record_id_e.error().message );
	const RecordID record_id { record_id_e.value() };
	db::DBBindings bindings {};
	bindings.bind( record_id );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    file_info.cluster_id,
					    file_info.cluster_delete_time IS NOT NULL
					FROM file_info
					WHERE file_info.record_id = $1
				)SQL",
				std::move( bindings ) )
			.rows< std::optional< ClusterID >, std::optional< bool > >()
	};

	if ( rows.empty() ) co_return http::Response::error( 404, std::format( "Record {} has no file info", record_id ) );

	const auto [ cluster_id, deletion_recorded ] { rows.row( 0 ) };
	if ( !deletion_recorded.has_value() )
		co_return http::Response::error( 404, std::format( "Record {} has no file info", record_id ) );

	if ( deletion_recorded.value() )
	{
		co_return http::JsonResponse< RecordFileDeletedResponse > { { false } };
	}

	if ( cluster_id.has_value() )
	{
		auto location_e { co_await filesystem::findRecordFilePath( db, record_id ) };
		if ( !location_e.has_value() ) co_return http::Response::error( 503, location_e.error() );

		auto& optional_location { location_e.value() };
		if ( !optional_location.has_value() )
			co_return http::Response::error( 409, "The record no longer has an assigned file cluster" );

		auto& location { optional_location.value() };
		if ( location.cluster().readonly() )
			co_return http::Response::error( 409, "The record's cluster is read-only" );

		const auto verified_e { location.verifySync() };
		if ( !verified_e.has_value() ) co_return http::Response::error( 503, verified_e.error() );

		const auto removed { co_await IOUring::getInstance().removeFile( location.path() ) };
		if ( removed != 0 && removed != -ENOENT )
			co_return http::Response::error( 500, std::format( "Could not delete record file: errno {}", removed ) );
	}

	db::DBBindings update_bindings {};
	update_bindings.bind( record_id );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
				UPDATE
				    file_info
				SET cluster_id = NULL,
				    cluster_delete_time = now()
				WHERE record_id = $1
				    AND cluster_delete_time IS NULL
			)SQL",
			std::move( update_bindings ) )
		.result();
	co_return http::JsonResponse< RecordFileDeletedResponse > { { true } };
}

} // namespace idhan::httpapi
