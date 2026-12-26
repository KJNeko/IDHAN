#include "tags.hpp"

#include <algorithm>
#include <format>
#include <simdjson.h>

#include "db/LookupCaches.hpp"
#include "db/tagDomainCounts.hpp"
#include "idValidation.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "jsonBody.hpp"
#include "logging/format_ns.hpp"
#include "logging/log.hpp"
#include "tagHelpers.hpp"

namespace idhan::httpapi
{

static http::HTTPTask< std::expected< std::vector< TagDomainID >, http::Response > > tagCountDomains(
	db::DBContext& db,
	std::vector< TagDomainID > domains );

namespace
{
// Tag identities are append-only. Counts and relationships must be read afresh.
struct TagMetadata
{
	TagInfoResponse::Namespace tag_namespace;
	TagInfoResponse::Subtag subtag;
};

struct TagMetadataBytes
{
	std::size_t operator()( TagID id, const TagMetadata& tag ) const
	{
		using db::cache::EstimatedBytes;
		return EstimatedBytes {}( id, tag ) + EstimatedBytes::extra( tag.tag_namespace.text )
		     + EstimatedBytes::extra( tag.subtag.text );
	}
};

auto& tagMetadataCache()
{
	static LRUCache< TagID, TagMetadata, TagMetadataBytes > cache { db::cache::budget( "tag_metadata_kb", 8192 ) };
	return cache;
}

runtime::Task< std::optional< TagMetadata > > findTagMetadata( db::DBContext& db, TagID tag_id )
{
	auto& cache { tagMetadataCache() };
	if ( auto tag = cache.lookup( tag_id ) ) co_return tag;

	db::DBBindings bindings {};
	bindings.bind( tag_id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    t.namespace_id,
					    tn.namespace_text,
					    t.subtag_text
					FROM tags t
					    JOIN tag_namespaces tn ON tn.namespace_id = t.namespace_id
					WHERE t.tag_id = $1
				)SQL",
				std::move( bindings ) )
			.rows< NamespaceID, std::string, std::string >()
	};

	if ( rows.empty() ) co_return std::nullopt;

	auto [ namespace_id, namespace_text, subtag_text ] = rows.row( 0 );
	db::cache::namespaceNames().insert( namespace_id, namespace_text );
	TagMetadata tag { { namespace_id, std::move( namespace_text ) }, { std::move( subtag_text ) } };
	cache.insert( tag_id, tag );
	co_return tag;
}
} // namespace

caching::CacheStats tag_cache::metadataStats()
{
	return tagMetadataCache().stats();
}

static http::HTTPTask< http::JsonResult< TagInfoResponse > > getTagInfo(
	db::DBContext& db,
	const TagID tag_id,
	std::vector< TagDomainID > domains )
{
	if ( tag_id <= 0 ) co_return http::Response::error( 400, "tag_id must be positive" );

	auto tag { co_await findTagMetadata( db, tag_id ) };
	if ( !tag )
		co_return http::Response::error(
			400,
			std::format(
				"TagID {} was not found. Either you tried to request it before it was committed, or it does not exist",
				tag_id ) );

	const auto counts { co_await db::tagDomainCounts( db, tag_id, std::move( domains ) ) };
	std::int64_t storage_count {};
	std::int64_t display_count {};
	for ( const auto& count : counts )
	{
		storage_count = std::max( storage_count, count.storage_count );
		display_count = std::max( display_count, count.display_count );
	}

	TagInfoResponse response {
		tag_id, std::move( tag->tag_namespace ), std::move( tag->subtag ), storage_count, display_count, {}
	};
	response.domain_counts.reserve( counts.size() );
	for ( const auto& count : counts )
		response.domain_counts.push_back( { count.domain_id, count.storage_count, count.display_count } );

	co_return http::JsonResponse< TagInfoResponse > { std::move( response ) };
}

http::HTTPTask< http::JsonResult< TagInfoResponse > > getTagInfoFromPath(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< GetTagInfoFromPathQuery > query )
{
	const auto tag_id { *context.parameters().scalar< TagID >( "tag_id" ) };

	auto domains { co_await tagCountDomains( db, std::move( query.value.tag_domains ) ) };
	if ( !domains ) co_return std::move( domains.error() );

	co_return co_await getTagInfo( db, tag_id, std::move( *domains ) );
}

http::HTTPTask< http::JsonResult< TagInfoResponse > > getTagInfoFromQuery(
	db::DBContext& db,
	http::Query< GetTagInfoFromQueryQuery > query )
{
	const auto tag_id { query.value.tag_id ? query.value.tag_id : query.value.tag_ids };
	if ( !tag_id ) co_return http::Response::error( 400, "tag_id or tag_ids query parameter is required" );

	auto domains { co_await tagCountDomains( db, std::move( query.value.tag_domains ) ) };
	if ( !domains ) co_return std::move( domains.error() );

	co_return co_await getTagInfo( db, *tag_id, std::move( *domains ) );
}

http::HTTPTask< http::JsonResult< TagSearchResponse > > searchNativeTags(
	db::DBContext& db,
	http::Query< TagSearchParameters > query )
{
	auto key { tag_cache::key( query.value.tag ) };
	if ( const auto id { tag_cache::lookup( key ) } )
		co_return http::JsonResponse< TagSearchResponse > { { *id, true } };

	db::DBBindings bindings {};
	bindings.bind( query.value.tag );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT tag_id
					FROM tags
					WHERE tag_text = fold_tag_text($1)
					ORDER BY tag_id
					LIMIT 1
				)SQL",
				std::move( bindings ) )
			.rows< TagID >()
	};

	if ( !rows.empty() )
	{
		const auto id { std::get< 0 >( rows.row( 0 ) ) };
		tag_cache::insert( std::move( key ), id );
		co_return http::JsonResponse< TagSearchResponse > { { id, true } };
	}

	co_return http::JsonResponse< TagSearchResponse > {};
}

http::HTTPTask< std::vector< SimilarTag > > getSimilarTags(
	db::DBContext& db,
	std::string search_value,
	const std::size_t limit,
	const bool include_unused,
	const TagCountDisplayType display,
	std::vector< TagDomainID > domains,
	std::optional< searchfetch::FileScope > files )
{
	constexpr std::size_t max_limit { 256 };

	if ( search_value.starts_with( '-' ) ) search_value.erase( 0, 1 );
	if ( search_value.empty() || limit == 0 ) co_return std::vector< SimilarTag > {};

	// An unanchored LIKE pattern needs at least three characters for a trigram lookup.
	// Count UTF-8 leading bytes so a two-character prefix works in any script.
	const auto characters {
		std::ranges::count_if( search_value, []( unsigned char byte ) { return ( byte & 0xc0 ) != 0x80; } )
	};
	const bool prefix_search { characters < 3 };

	constexpr std::string_view prefix_query {
		//language=postgresql
		R"SQL(
			SELECT tag_text, tag_id, similarity(tag_text, fold_tag_text($1))::double precision, use_count
			FROM tags
			CROSS JOIN LATERAL (
			    {}
			) counts
			WHERE (tag_text ^@ fold_tag_text($1) OR subtag_text ^@ fold_tag_text($1))
			    AND ($4 OR use_count > 0)
			ORDER BY
			    (tag_text = fold_tag_text($1)) DESC,
			    (subtag_text = fold_tag_text($1) OR subtag_text ^@ (fold_tag_text($1) || ' ')) DESC,
			    use_count DESC,
			    tag_id
			LIMIT $2
		)SQL"
	};

	constexpr std::string_view substring_query {
		//language=postgresql
		R"SQL(
			WITH matches AS (
			    SELECT
			        tags.tag_text,
			        tags.tag_id,
			        similarity(tags.tag_text, fold_tag_text($1)) AS score,
			        counts.use_count
			    FROM tags
			    CROSS JOIN LATERAL (
			        {}
			    ) counts
			    WHERE tags.tag_text LIKE '%' || fold_tag_text($1) || '%'
			)
			SELECT tag_text, tag_id, score::double precision AS similarity, use_count
			FROM matches
			WHERE $4 OR use_count > 0
			ORDER BY
			    (tag_text = fold_tag_text($1)) DESC,
			    (score * use_count) DESC,
			    similarity DESC,
			    tag_id
			LIMIT $2
		)SQL"
	};

	db::DBBindings bindings {};
	bindings.bind( search_value );
	bindings.bind( static_cast< std::int64_t >( std::min( limit, max_limit ) ) );
	bindings.bind( domains );
	bindings.bind( include_unused );

	std::string counts;
	if ( files )
	{
		const auto mode =
			display == TagCountDisplayType::storage ? HydrusDisplayType::STORED : HydrusDisplayType::DISPLAY;
		counts = format_ns::format(
			R"SQL(
				SELECT COUNT(DISTINCT m.record_id) AS use_count
				FROM {} m JOIN file_info fi USING(record_id)
				WHERE m.tag_id = tags.tag_id
				    AND (cardinality($3::smallint[]) = 0 OR m.tag_domain_id = ANY ($3::smallint[]))
				    AND {}
			)SQL",
			searchfetch::tagMappingTable( mode ),
			files->predicate( bindings ) );
	}
	else
	{
		bindings.bind( display == TagCountDisplayType::combined );
		bindings.bind( display == TagCountDisplayType::storage );
		counts = R"SQL(
			        SELECT COALESCE(MAX(CASE
			            WHEN $5 THEN GREATEST(storage_count, display_count)
			            WHEN $6 THEN storage_count
			            ELSE display_count
			        END), 0) AS use_count
			        FROM tag_counts
			        WHERE tag_counts.tag_id = tags.tag_id
			            AND (cardinality($3::smallint[]) = 0 OR tag_domain_id = ANY ($3::smallint[]))
		)SQL";
	}

	auto query {
		prefix_search ? format_ns::format( prefix_query, counts ) : format_ns::format( substring_query, counts )
	};
	const auto rows { co_await db.query( std::move( query ), std::move( bindings ) )
	                      .rows< std::string, TagID, double, std::int64_t >() };

	std::vector< SimilarTag > out {};
	out.reserve( rows.size() );
	for ( const auto& [ tag_text, tag_id, similarity, count ] : rows )
	{
		db::cache::tagNames().insert( tag_id, tag_text );
		out.push_back( SimilarTag { tag_text, similarity, tag_id, count } );
	}

	co_return out;
}

static http::HTTPTask< std::expected< std::vector< TagDomainID >, http::Response > > tagCountDomains(
	db::DBContext& db,
	std::vector< TagDomainID > domains )
{
	std::ranges::sort( domains );
	const auto duplicates { std::ranges::unique( domains ) };
	domains.erase( duplicates.begin(), duplicates.end() );

	if ( domains.empty() ) co_return domains;
	if ( domains.front() <= 0 )
		co_return std::unexpected( http::Response::error( 400, "tag_domains must contain positive IDs" ) );

	auto& cache { db::cache::tagDomains() };
	const auto generation { cache.generation() };
	std::vector< TagDomainID > missing;
	for ( const auto id : domains )
		if ( !cache.lookup( id ) ) missing.push_back( id );

	if ( missing.empty() ) co_return domains;

	db::DBBindings bindings {};
	bindings.bind( missing );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT tag_domain_id, domain_name
					FROM tag_domains
					WHERE tag_domain_id = ANY ($1)
					ORDER BY tag_domain_id
				)SQL",
				std::move( bindings ) )
			.rows< TagDomainID, std::string >()
	};

	std::size_t found { 0 };
	for ( const auto& [ id, name ] : rows )
	{
		if ( id != missing[ found ] ) break;
		cache.insert( id, name, generation );
		++found;
	}

	if ( found != missing.size() )
		co_return std::unexpected(
			http::Response::error( 404, std::format( "Tag domain {} does not exist", missing[ found ] ) ) );

	co_return domains;
}

http::HTTPTask< http::JsonResult< std::vector< SimilarTag > > > autocomplete(
	db::DBContext& db,
	http::Query< AutocompleteQuery > query )
{
	auto selected_domains { std::move( query.value.tag_domains ) };
	if ( selected_domains.empty() && query.value.tag_domain ) selected_domains.push_back( *query.value.tag_domain );

	auto domains { co_await tagCountDomains( db, std::move( selected_domains ) ) };
	if ( !domains ) co_return std::move( domains.error() );

	auto results { co_await getSimilarTags(
		db,
		query.value.tag,
		query.value.limit,
		query.value.include_unused,
		query.value.tag_display_type,
		std::move( *domains ) ) };
	co_return http::JsonResponse< std::vector< SimilarTag > > { std::move( results ) };
}

http::HTTPTask< http::JsonResult< std::vector< TagID > > > lookupTags(
	db::DBContext& db,
	http::JsonBody< std::vector< CreateTagsFromRequestBodyElement > > body )
{
	std::vector< TagID > ids( body.value.size(), 0 );
	if ( ids.empty() ) co_return http::JsonResponse< std::vector< TagID > > { std::move( ids ) };

	std::vector< std::string > namespaces, subtags;
	namespaces.reserve( ids.size() );
	subtags.reserve( ids.size() );
	for ( auto& pair : body.value )
	{
		namespaces.push_back( std::move( pair.tag_namespace ) );
		subtags.push_back( std::move( pair.subtag ) );
	}

	// Match createBatchTags normalization without inserting namespaces or tags.
	db::DBBindings bindings;
	bindings.bind( namespaces );
	bindings.bind( subtags );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
				SELECT t.tag_id, input.ord
				FROM unnest($1::text[], $2::text[]) WITH ORDINALITY AS input(ns, subtag, ord)
				JOIN tag_namespaces n ON n.namespace_text = fold_tag_text(input.ns)
				JOIN tags t ON t.namespace_id = n.namespace_id AND t.subtag_text = fold_tag_text(input.subtag)
			)SQL",
				std::move( bindings ) )
			.rows< TagID, std::int64_t >()
	};
	for ( const auto& [ id, ord ] : rows ) ids[ static_cast< std::size_t >( ord ) - 1 ] = id;
	co_return http::JsonResponse< std::vector< TagID > > { std::move( ids ) };
}

http::HTTPTask< http::JsonResult< std::vector< CreatedTagResponse > > > createTagsFromRequest(
	db::DBContext& db,
	http::RequestContext context )
{
	auto body_e { readValidatedJsonBody( context ) };
	if ( !body_e ) co_return std::move( body_e.error() );

	simdjson::dom::parser parser;
	simdjson::dom::array items {};
	try
	{
		if ( parser.parse( body_e->data(), body_e->size() ).get( items ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid json object. Expected array as root item" );
	}
	catch ( const simdjson::simdjson_error& e )
	{
		co_return http::Response::error( 400, e.what() );
	}

	std::vector< std::pair< std::string, std::string > > tag_pairs {};
	tag_pairs.reserve( items.size() );
	for ( const simdjson::dom::element item : items )
	{
		std::string_view tag_namespace {}, subtag {};
		if ( item[ "namespace" ].get( tag_namespace ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid namespace: Expected string" );
		if ( item[ "subtag" ].get( subtag ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "Invalid subtag: Expected string" );

		tag_pairs.emplace_back( tag_namespace, subtag );
	}

	auto tag_ids_e { co_await createTagsFromPairs( std::move( tag_pairs ), db ) };
	if ( !tag_ids_e.has_value() ) co_return std::move( tag_ids_e.error() );

	// value() requires a copyable error type; Response is move-only.
	const auto& tag_ids { *tag_ids_e };
	std::vector< CreatedTagResponse > created;
	created.reserve( tag_ids.size() );
	for ( const auto tag_id : tag_ids ) created.push_back( { tag_id } );

	co_return http::JsonResponse< std::vector< CreatedTagResponse > > { std::move( created ) };
}

http::HTTPTask< http::JsonResult< TagDomainInfo > > createTagDomain( db::DBContext& db, http::RequestContext context )
{
	auto body_e { readValidatedJsonBody( context ) };
	if ( !body_e ) co_return std::move( body_e.error() );

	simdjson::dom::parser parser;
	std::string_view name {};
	try
	{
		const simdjson::dom::element root { parser.parse( body_e->data(), body_e->size() ) };
		if ( !root.is_object() )
			co_return http::Response::error( 400, "Invalid json object. Expected object as root item" );
		if ( root[ "name" ].get( name ) != simdjson::SUCCESS )
			co_return http::Response::error( 400, "No valid json input" );
	}
	catch ( const simdjson::simdjson_error& e )
	{
		co_return http::Response::error( 400, e.what() );
	}

	auto result { co_await ensureTagDomain( std::string { name }, db ) };
	if ( !result )
		co_return http::Response::error( 500, std::format( "Error creating new domain with name {}", name ) );

	if ( !result->created )
	{
		log::debug( "Found existing tag domain with name '{}'", name );

		co_return http::serializeResponse( http::JsonResponse< TagDomainInfo, 409 > { std::move( result->domain ) } );
	}

	log::debug( "Created tag domain '{}' as id {}", name, result->domain.id );
	co_return http::JsonResponse< TagDomainInfo > { std::move( result->domain ) };
}

http::HTTPTask< http::JsonResult< std::vector< TagDomainInfo > > > getTagDomains(
	db::DBContext& db,
	[[maybe_unused]] http::RequestContext context )
{
	auto domains { co_await listTagDomains( db ) };

	co_return http::JsonResponse< std::vector< TagDomainInfo > > { std::move( domains ) };
}

http::HTTPTask< http::JsonResult< TagDomainInfo > > getTagDomainInfo( db::DBContext& db, http::RequestContext context )
{
	const auto tag_domain_id_e { context.parameters().scalar< TagDomainID >( "tag_domain_id" ) };
	if ( !tag_domain_id_e ) co_return http::Response::error( 400, tag_domain_id_e.error().message );

	const auto domain { co_await findTagDomain( *tag_domain_id_e, db ) };
	if ( !domain )
		co_return http::Response::error( 404, std::format( "Domain id {} does not exist", *tag_domain_id_e ) );

	co_return http::JsonResponse< TagDomainInfo > { domain.value() };
}

http::HTTPTask< http::JsonResult< DeletedTagDomainResponse > > deleteTagDomain(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto tag_domain_id_e { context.parameters().scalar< TagDomainID >( "tag_domain_id" ) };
	if ( !tag_domain_id_e ) co_return http::Response::error( 400, tag_domain_id_e.error().message );

	db::DBBindings bindings {};
	bindings.bind( *tag_domain_id_e );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					DELETE FROM tag_domains
					WHERE tag_domain_id = $1
					RETURNING tag_domain_id
				)SQL",
				std::move( bindings ) )
			.rows< TagDomainID >()
	};

	if ( rows.empty() )
		co_return http::Response::error( 404, std::format( "Failed to find tag domain by id {}", *tag_domain_id_e ) );

	db::cache::tagDomains().erase( *tag_domain_id_e );
	co_return http::JsonResponse< DeletedTagDomainResponse > { { std::get< 0 >( rows.row( 0 ) ) } };
}

} // namespace idhan::httpapi
