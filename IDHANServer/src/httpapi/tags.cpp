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

http::HTTPTask< http::JsonResult< std::vector< RelationshipSetInfo > > > listRelationshipSets(
	db::DBContext& db,
	http::Query< RelationshipSetQuery > query )
{
	db::DBBindings bindings {};
	bindings.bind( query.value.tag_domain_id );
	const auto rows {
		co_await db
			.query(
				R"SQL(
			SELECT s.relationship_set_id, s.name, d.tag_domain_id IS NOT NULL
			FROM tag_relationship_sets s LEFT JOIN tag_relationship_set_domains d
			ON d.relationship_set_id=s.relationship_set_id AND d.tag_domain_id=$1
			ORDER BY s.name, s.relationship_set_id
		)SQL",
				std::move( bindings ) )
			.rows< Integer, std::string, bool >()
	};
	std::vector< RelationshipSetInfo > sets;
	for ( const auto& [ id, name, subscribed ] : rows ) sets.push_back( { id, name, subscribed } );
	co_return http::JsonResponse< std::vector< RelationshipSetInfo > > { std::move( sets ) };
}

http::HTTPTask< http::JsonResult< std::vector< RelationshipStep > > > previewRelationships(
	db::DBContext& db,
	http::Query< RelationshipPreviewQuery > query )
{
	const auto& input { query.value };
	if ( input.tag_ids.empty() || input.tag_ids.size() > 64 || input.set_ids.size() > 128
	     || ( input.inspect && input.tag_ids.size() != 1 ) )
		co_return http::Response::error( 400, "Choose one tag to inspect or 1–64 tags to test, and at most 128 sets." );

	if ( input.offset && !input.inspect )
		co_return http::Response::error( 400, "Only direct relationship inspection supports an offset." );

	db::DBBindings bindings {};
	bindings.bind( input.tag_domain_id );
	bindings.bind( input.tag_ids );
	bindings.bind( input.set_ids );
	std::string sql { "SELECT * FROM preview_tag_rules($1::smallint,$2::integer[],$3::integer[],$4::boolean)" };
	if ( input.offset )
	{
		// Continue in the same stable order as the first page from preview_tag_rules.
		bindings.bind( input.offset );
		sql = R"SQL(
			SELECT r.kind,r.src,a.tag_text,r.dst,b.tag_text,r.set_id
			FROM (
				SELECT * FROM tag_rule_sources
				WHERE (tag_domain_id=$1 OR set_id=ANY($3::integer[]))
				  AND (src=($2::integer[])[1] OR dst=($2::integer[])[1])
				ORDER BY kind,set_id,src,dst LIMIT 501 OFFSET $4::integer
			) r JOIN tags a ON a.tag_id=r.src JOIN tags b ON b.tag_id=r.dst
			ORDER BY r.kind,r.set_id,r.src,r.dst
		)SQL";
	}
	else
		bindings.bind( input.inspect );

	try
	{
		auto transaction { co_await db.transaction() };
		co_await transaction.query( "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ" ).result();
		co_await transaction.query( "SET LOCAL statement_timeout = '30s'" ).result();
		const auto rows { co_await transaction.query( std::move( sql ), std::move( bindings ) )
		                      .rows< std::string, TagID, std::string, TagID, std::string, Integer >() };
		co_await transaction.rollback();

		std::vector< RelationshipStep > steps;
		for ( const auto& [ kind, id, text, related_id, related_text, set_id ] : rows )
			steps.push_back( { kind, id, text, related_id, related_text, set_id } );
		co_return http::JsonResponse< std::vector< RelationshipStep > > { std::move( steps ) };
	}
	catch ( const std::exception& e )
	{
		const std::string_view detail { e.what() };
		if ( detail.contains( "Unknown preview input" ) )
			co_return http::Response::error( 404, "A selected domain, tag or relationship set no longer exists." );
		for ( const auto prefix : { "Cycle detected", "Conflicting alias targets" } )
		{
			const auto start { detail.find( prefix ) };
			if ( start != std::string_view::npos )
				co_return http::Response::error(
					409, std::string { detail.substr( start, detail.find( '\n', start ) - start ) } );
		}
		throw;
	}
}

http::HTTPTask< http::JsonResult< TagRelationshipsResponse > > getTagRelationships(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto domain_id_e { context.parameters().scalar< TagDomainID >( "domain_id" ) };
	if ( !domain_id_e ) co_return http::Response::error( 400, domain_id_e.error().message );
	const auto tag_id_e { context.parameters().scalar< TagID >( "tag_id" ) };
	if ( !tag_id_e ) co_return http::Response::error( 400, tag_id_e.error().message );

	db::DBBindings bindings {};
	bindings.bind( *tag_id_e );
	bindings.bind( *domain_id_e );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
				SELECT 'parent' AS relation, parent_id AS tag_id
				FROM tag_parents WHERE child_id = $1 AND tag_domain_id = $2
				UNION ALL
				SELECT 'child', child_id
				FROM tag_parents WHERE parent_id = $1 AND tag_domain_id = $2
				UNION ALL
				SELECT 'older', older_id
				FROM tag_siblings WHERE younger_id = $1 AND tag_domain_id = $2
				UNION ALL
				SELECT 'younger', younger_id
				FROM tag_siblings WHERE older_id = $1 AND tag_domain_id = $2
				UNION ALL
				SELECT 'alias', alias_id
				FROM tag_aliases WHERE aliased_id = $1 AND tag_domain_id = $2
				UNION ALL
				SELECT 'aliased', aliased_id
				FROM tag_aliases WHERE alias_id = $1 AND tag_domain_id = $2
			)SQL",
				std::move( bindings ) )
			.rows< std::string, TagID >()
	};

	TagRelationshipsResponse response {};
	for ( const auto& [ relation, id ] : rows )
	{
		if ( relation == "parent" )
			response.parents.push_back( id );
		else if ( relation == "child" )
			response.children.push_back( id );
		else if ( relation == "older" )
			response.older_siblings.push_back( id );
		else if ( relation == "younger" )
			response.younger_siblings.push_back( id );
		else if ( relation == "alias" )
			response.aliases.push_back( id );
		else if ( relation == "aliased" )
			response.aliased.push_back( id );
	}

	co_return http::JsonResponse< TagRelationshipsResponse > { std::move( response ) };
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
	const HydrusDisplayType display,
	std::vector< TagDomainID > domains )
{
	constexpr std::size_t max_limit { 256 };

	const bool is_negative { search_value.starts_with( '-' ) };
	const std::string real_search_value { is_negative ? search_value.substr( 1 ) : search_value };
	const auto wrapped_search_value { format_ns::format( "%{}%", real_search_value ) };

	constexpr std::string_view query{
		//language=postgresql
		R"SQL(
			WITH matches AS (
			    SELECT
			        tags.tag_text,
			        tags.tag_id,
			        similarity(tags.tag_text, fold_tag_text($2)) AS score,
			        counts.use_count
			    FROM tags
			    CROSS JOIN LATERAL (
			        SELECT COALESCE(MAX(CASE WHEN $5 THEN storage_count ELSE display_count END), 0) AS use_count
			        FROM tag_counts
			        WHERE tag_counts.tag_id = tags.tag_id
			            AND (cardinality($4::smallint[]) = 0 OR tag_domain_id = ANY ($4::smallint[]))
			    ) counts
			    WHERE tags.tag_text LIKE fold_tag_text($1)
			)
			SELECT tag_text, tag_id, score::double precision AS similarity, use_count
			FROM matches
			WHERE $6 OR use_count > 0
			ORDER BY
			    (tag_text = fold_tag_text($2)) DESC,
			    (score * use_count) DESC,
			    similarity DESC,
			    tag_id
			LIMIT $3
		)SQL"
	};

	db::DBBindings bindings {};
	bindings.bind( wrapped_search_value );
	bindings.bind( real_search_value );
	bindings.bind( static_cast< std::int64_t >( std::min( limit, max_limit ) ) );
	bindings.bind( domains );
	bindings.bind( display == HydrusDisplayType::STORED );
	bindings.bind( include_unused );

	const auto rows { co_await db.query( std::string { query }, std::move( bindings ) )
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

	const auto display {
		query.value.tag_display_type == TagCountDisplayType::storage ?
			HydrusDisplayType::STORED :
			HydrusDisplayType::DISPLAY
	};
	auto results { co_await getSimilarTags(
		db, query.value.tag, query.value.limit, query.value.include_unused, display, std::move( *domains ) ) };

	co_return http::JsonResponse< std::vector< SimilarTag > > { std::move( results ) };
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

struct RelationshipPairs
{
	std::vector< TagID > first_ids;
	std::vector< TagID > second_ids;
};

[[nodiscard]] static std::expected< RelationshipPairs, http::Response > parseRelationshipPairs(
	http::RequestContext& context,
	const std::string_view a_key,
	const std::string_view b_key,
	const std::string_view create_action = {} )
{
	auto body { readValidatedJsonBody( context ) };
	if ( !body ) return std::unexpected( std::move( body.error() ) );

	simdjson::dom::parser parser;
	simdjson::dom::array items {};
	try
	{
		if ( parser.parse( body->data(), body->size() ).get( items ) != simdjson::SUCCESS )
			return std::unexpected( http::Response::error( 400, "Invalid json object. Expected array as root item" ) );
	}
	catch ( const simdjson::simdjson_error& e )
	{
		return std::unexpected( http::Response::error( 400, e.what() ) );
	}

	RelationshipPairs pairs;
	pairs.first_ids.reserve( items.size() );
	pairs.second_ids.reserve( items.size() );

	for ( const simdjson::dom::element item : items )
	{
		std::int64_t a {}, b {};
		if ( item[ a_key ].get( a ) != simdjson::SUCCESS )
			return std::unexpected(
				http::Response::error( 400, std::format( "Invalid {} item: Must be in TagID form", a_key ) ) );
		if ( item[ b_key ].get( b ) != simdjson::SUCCESS )
			return std::unexpected(
				http::Response::error( 400, std::format( "Invalid {} item: Must be in TagID form", b_key ) ) );

		auto a_id { positiveId< TagID >( a, a_key ) };
		if ( !a_id ) return std::unexpected( std::move( a_id.error() ) );

		auto b_id { positiveId< TagID >( b, b_key ) };
		if ( !b_id ) return std::unexpected( std::move( b_id.error() ) );

		if ( !create_action.empty() && *a_id == *b_id )
			return std::unexpected(
				http::Response::error(
					400, std::format( "Cannot {} a tag to itself {} == {}", create_action, *a_id, *b_id ) ) );

		pairs.first_ids.push_back( *a_id );
		pairs.second_ids.push_back( *b_id );
	}

	return pairs;
}

static runtime::Task<> writeRelationshipPairs(
	db::DBContext& db,
	const TagDomainID tag_domain_id,
	const RelationshipPairs& pairs,
	std::string sql )
{
	auto transaction { co_await db.transaction() };
	db::DBBindings bindings {};
	bindings.bind( tag_domain_id );
	bindings.bind( pairs.first_ids );
	bindings.bind( pairs.second_ids );
	co_await transaction.query( std::move( sql ), std::move( bindings ) ).result();
	co_await transaction.commit();
}

static http::HTTPTask< http::JsonResult< TagUpdateResponse > > createRelationshipPairs(
	db::DBContext& db,
	http::RequestContext context,
	const TagDomainID tag_domain_id,
	const std::string_view a_key,
	const std::string_view b_key,
	std::string insert_sql,
	const std::string_view action )
{
	auto pairs { parseRelationshipPairs( context, a_key, b_key, action ) };
	if ( !pairs ) co_return std::move( pairs.error() );

	std::vector< TagID > referenced_tags;
	referenced_tags.reserve( pairs->first_ids.size() * 2 );
	referenced_tags.append_range( pairs->first_ids );
	referenced_tags.append_range( pairs->second_ids );

	auto validation { co_await validateRelationshipIds( tag_domain_id, std::move( referenced_tags ), db ) };
	if ( !validation ) co_return std::move( validation.error() );

	try
	{
		co_await writeRelationshipPairs( db, tag_domain_id, *pairs, std::move( insert_sql ) );
	}
	catch ( const std::exception& e )
	{
		const std::string_view message { e.what() };
		const auto kind { action == "alias" ? "aliases" : std::format( "{}s", action ) };
		if ( message.contains( "Cycle detected" ) || message.contains( "Conflicting alias targets" ) )
		{
			log::warn( "Rejected {} batch ({} pairs) | {}", kind, pairs->first_ids.size(), message );
			co_return http::Response::error( 409, std::format( "Error adding {}: {}", kind, message ) );
		}

		co_return http::Response::error( 500, std::format( "Error adding {}: {}", kind, message ) );
	}

	co_return http::JsonResponse< TagUpdateResponse > {};
}

static http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeRelationshipPairs(
	db::DBContext& db,
	http::RequestContext context,
	const TagDomainID tag_domain_id,
	const std::string_view a_key,
	const std::string_view b_key,
	std::string delete_sql )
{
	auto pairs { parseRelationshipPairs( context, a_key, b_key ) };
	if ( !pairs ) co_return std::move( pairs.error() );

	try
	{
		co_await writeRelationshipPairs( db, tag_domain_id, *pairs, std::move( delete_sql ) );
	}
	catch ( const std::exception& e )
	{
		if ( std::string_view { e.what() }.contains( "Cycle detected" ) )
		{
			log::warn(
				"Rejected removal of {} / {} pairs ({} pairs) | {}", a_key, b_key, pairs->first_ids.size(), e.what() );
			co_return http::Response::error( 409, e.what() );
		}

		co_return http::Response::error( 500, std::format( "Error removing relationship: {}", e.what() ) );
	}

	co_return http::JsonResponse< TagUpdateResponse > {};
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > createTagParents(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< CreateTagParentsQuery > query )
{
	co_return co_await createRelationshipPairs(
		db,
		std::move( context ),
		query.value.tag_domain_id,
		"parent_id",
		"child_id",
		//language=postgresql
		R"SQL(
			INSERT INTO tag_domain_parents (tag_domain_id, parent_tag_id, child_tag_id)
			SELECT $1::smallint, p.a, p.b
			FROM unnest($2::integer[], $3::integer[]) p(a,b)
			ON CONFLICT DO NOTHING
		)SQL",
		"parent" );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > createTagAliases(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< CreateTagAliasesQuery > query )
{
	co_return co_await createRelationshipPairs(
		db,
		std::move( context ),
		query.value.tag_domain_id,
		"aliased_id",
		"alias_id",
		//language=postgresql
		R"SQL(
			INSERT INTO tag_domain_aliases (tag_domain_id, source_tag_id, target_tag_id)
			SELECT DISTINCT ON (p.a) $1::smallint, p.a, p.b
			FROM unnest($2::integer[], $3::integer[]) WITH ORDINALITY p(a,b,ordinal)
			ORDER BY p.a, p.ordinal DESC
			ON CONFLICT (tag_domain_id, source_tag_id) DO UPDATE
			    SET target_tag_id = EXCLUDED.target_tag_id
			    WHERE tag_domain_aliases.target_tag_id <> EXCLUDED.target_tag_id
		)SQL",
		"alias" );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > createTagSiblings(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< TagSiblingsQuery > query )
{
	co_return co_await createRelationshipPairs(
		db,
		std::move( context ),
		query.value.tag_domain_id,
		"older_id",
		"younger_id",
		//language=postgresql
		R"SQL(
			INSERT INTO tag_domain_siblings (tag_domain_id, older_id, younger_id)
			SELECT $1::smallint, p.a, p.b
			FROM unnest($2::integer[], $3::integer[]) p(a,b)
			ON CONFLICT DO NOTHING
		)SQL",
		"sibling" );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeTagParents(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< RemoveTagParentsQuery > query )
{
	co_return co_await removeRelationshipPairs(
		db,
		std::move( context ),
		query.value.tag_domain_id,
		"parent_id",
		"child_id",
		//language=postgresql
		R"SQL(
			DELETE FROM tag_domain_parents
			AS r USING unnest($2::integer[], $3::integer[]) p(a,b)
			WHERE r.tag_domain_id = $1
			    AND parent_tag_id = p.a
			    AND child_tag_id = p.b
		)SQL" );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeTagSiblings(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< TagSiblingsQuery > query )
{
	co_return co_await removeRelationshipPairs(
		db,
		std::move( context ),
		query.value.tag_domain_id,
		"older_id",
		"younger_id",
		//language=postgresql
		R"SQL(
			DELETE FROM tag_domain_siblings
			AS r USING unnest($2::integer[], $3::integer[]) p(a,b)
			WHERE r.tag_domain_id = $1
			    AND older_id = p.a
			    AND younger_id = p.b
		)SQL" );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeTagAliases(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< RemoveTagAliasesQuery > query )
{
	co_return co_await removeRelationshipPairs(
		db,
		std::move( context ),
		query.value.tag_domain_id,
		"aliased_id",
		"alias_id",
		//language=postgresql
		R"SQL(
			DELETE FROM tag_domain_aliases
			AS r USING unnest($2::integer[], $3::integer[]) p(a,b)
			WHERE r.tag_domain_id = $1
			    AND source_tag_id = p.a
			    AND target_tag_id = p.b
		)SQL" );
}

} // namespace idhan::httpapi
