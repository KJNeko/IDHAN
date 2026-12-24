#include <algorithm>
#include <format>
#include <simdjson.h>

#include "idValidation.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/db/DBError.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "jsonBody.hpp"
#include "tagHelpers.hpp"
#include "tags.hpp"

namespace idhan::httpapi
{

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
	std::string sql { "SELECT * FROM preview_tag_rules($1::smallint,$2::bigint[],$3::integer[],$4::boolean)" };
	if ( input.offset )
	{
		// Continue in the same stable order as the first page from preview_tag_rules.
		bindings.bind( input.offset );
		sql = R"SQL(
			SELECT r.kind,r.src,a.tag_text,r.dst,b.tag_text,r.set_id,CASE WHEN r.set_id=0 THEN 'domain' ELSE 'sets' END
			FROM (
				SELECT * FROM tag_rule_sources
				WHERE (tag_domain_id=$1 OR set_id=ANY($3::integer[]))
				  AND (src=($2::bigint[])[1] OR dst=($2::bigint[])[1])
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
		co_await transaction.query( "SET LOCAL statement_timeout = '10s'" ).result();
		const auto rows { co_await transaction.query( std::move( sql ), std::move( bindings ) )
		                      .rows< std::string, TagID, std::string, TagID, std::string, Integer, std::string >() };
		co_await transaction.rollback();

		std::vector< RelationshipStep > steps;
		for ( const auto& [ kind, id, text, related_id, related_text, set_id, stage ] : rows )
			steps.push_back( { kind, id, text, related_id, related_text, set_id, stage } );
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

static http::HTTPTask< http::JsonResult< TagRelationshipsResponse > > directRelationships(
	db::DBContext& db,
	http::RequestContext context,
	bool shared,
	bool domain_only )
{
	const auto tag = context.parameters().scalar< TagID >( "tag_id" );
	if ( !tag ) co_return http::Response::error( 400, tag.error().message );
	db::DBBindings bindings;
	bindings.bind( *tag );
	std::string filter;
	if ( shared )
	{
		const auto id = context.parameters().scalar< Integer >( "set_id" );
		if ( !id ) co_return http::Response::error( 400, id.error().message );
		db::DBBindings check;
		check.bind( *id );
		const auto sets =
			co_await db
				.query(
					"SELECT relationship_set_id FROM tag_relationship_sets WHERE relationship_set_id=$1",
					std::move( check ) )
				.rows< Integer >();
		if ( sets.empty() ) co_return http::Response::error( 404, "Relationship set does not exist" );
		bindings.bind( *id );
		filter = "set_id=$2";
	}
	else
	{
		const auto domain = context.parameters().scalar< TagDomainID >( "domain_id" );
		if ( !domain ) co_return http::Response::error( 400, domain.error().message );
		bindings.bind( *domain );
		filter = "tag_domain_id=$2";
		if ( !domain_only )
			filter +=
				" OR set_id IN (SELECT relationship_set_id FROM tag_relationship_set_domains WHERE tag_domain_id=$2)";
	}
	const auto rows =
		co_await db
			.query(
				std::format(
					R"SQL(
        SELECT DISTINCT kind,src,dst FROM tag_rule_sources
        WHERE (src=$1 OR dst=$1) AND ({})
        ORDER BY kind,src,dst
    )SQL",
					filter ),
				std::move( bindings ) )
			.rows< std::string, TagID, TagID >();

	TagRelationshipsResponse response {};
	for ( const auto& [ kind, src, dst ] : rows )
	{
		const bool outgoing = src == *tag;
		const auto other = outgoing ? dst : src;
		if ( kind == "parent" )
			( outgoing ? response.parents : response.children ).push_back( other );
		else if ( kind == "suppresses" )
			( outgoing ? response.younger_siblings : response.older_siblings ).push_back( other );
		else if ( kind == "alias" )
			( outgoing ? response.aliases : response.aliased ).push_back( other );
	}
	co_return http::JsonResponse< TagRelationshipsResponse > { std::move( response ) };
}

http::HTTPTask< http::JsonResult< TagRelationshipsResponse > > getTagRelationships(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< DirectRelationshipsQuery > query )
{
	co_return co_await directRelationships( db, std::move( context ), false, query.value.domain_only );
}

http::HTTPTask< http::JsonResult< TagRelationshipsResponse > > getSetTagRelationships(
	db::DBContext& db,
	http::RequestContext context )
{
	co_return co_await directRelationships( db, std::move( context ), true, false );
}

struct RelationshipPairs
{
	std::vector< TagID > first_ids {};
	std::vector< TagID > second_ids {};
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

// SQL identifiers only come from the static rule definitions below.
struct Rule
{
	std::string_view action;
	std::string_view table;
	std::string_view first_key;
	std::string_view second_key;
	std::string_view first_column;
	std::string_view second_column;
};

static constexpr Rule parentRule { "parent", "parents", "child_id", "parent_id", "child_tag_id", "parent_tag_id" };
static constexpr Rule aliasRule { "alias", "aliases", "aliased_id", "alias_id", "source_tag_id", "target_tag_id" };
static constexpr Rule siblingRule { "sibling", "siblings", "older_id", "younger_id", "older_id", "younger_id" };

static http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listRules(
	db::DBContext& db,
	http::RequestContext context,
	bool shared,
	const Rule& rule )
{
	db::DBBindings bindings;
	if ( shared )
	{
		const auto id = context.parameters().scalar< Integer >( "set_id" );
		if ( !id ) co_return http::Response::error( 400, id.error().message );
		bindings.bind( *id );
	}
	else
	{
		const auto id = context.parameters().scalar< TagDomainID >( "domain_id" );
		if ( !id ) co_return http::Response::error( 400, id.error().message );
		bindings.bind( *id );
	}

	auto sql = std::format(
		R"SQL(
			SELECT a.tag_id, a.tag_text, b.tag_id, b.tag_text
			FROM tag_{}_{} r
			JOIN tags a ON a.tag_id=r.{}
			JOIN tags b ON b.tag_id=r.{}
			WHERE r.{}=$1
			ORDER BY a.tag_text, b.tag_text, a.tag_id, b.tag_id
		)SQL",
		shared ? "relationship" : "domain",
		rule.table,
		rule.first_column,
		rule.second_column,
		shared ? "relationship_set_id" : "tag_domain_id" );
	const auto rows =
		co_await db.query( std::move( sql ), std::move( bindings ) ).rows< TagID, std::string, TagID, std::string >();

	std::vector< TagRelationshipPair > pairs;
	pairs.reserve( rows.size() );
	for ( const auto& [ src, source, dst, destination ] : rows ) pairs.push_back( { src, source, dst, destination } );
	co_return http::JsonResponse< std::vector< TagRelationshipPair > > { std::move( pairs ) };
}

http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listDomainTagAliases(
	db::DBContext& db,
	http::RequestContext context )
{
	co_return co_await listRules( db, std::move( context ), false, aliasRule );
}

http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listDomainTagParents(
	db::DBContext& db,
	http::RequestContext context )
{
	co_return co_await listRules( db, std::move( context ), false, parentRule );
}

http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listDomainTagSiblings(
	db::DBContext& db,
	http::RequestContext context )
{
	co_return co_await listRules( db, std::move( context ), false, siblingRule );
}

http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listSetTagAliases(
	db::DBContext& db,
	http::RequestContext context )
{
	co_return co_await listRules( db, std::move( context ), true, aliasRule );
}

http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listSetTagParents(
	db::DBContext& db,
	http::RequestContext context )
{
	co_return co_await listRules( db, std::move( context ), true, parentRule );
}

http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listSetTagSiblings(
	db::DBContext& db,
	http::RequestContext context )
{
	co_return co_await listRules( db, std::move( context ), true, siblingRule );
}

static std::string ruleStatement( const Rule& rule, bool shared, bool create )
{
	const auto table = std::format( "tag_{}_{}", shared ? "relationship" : "domain", rule.table );
	const auto owner = shared ? "relationship_set_id" : "tag_domain_id";
	if ( !create )
		return std::format(
			R"SQL(
            DELETE FROM {} AS r USING unnest($2::bigint[], $3::bigint[]) p(a,b)
            WHERE r.{}=$1 AND r.{}=p.a AND r.{}=p.b
        )SQL",
			table,
			owner,
			rule.first_column,
			rule.second_column );

	if ( rule.action == "alias" )
		return std::format(
			R"SQL(
            INSERT INTO {} AS r ({},source_tag_id,target_tag_id)
            SELECT DISTINCT ON (p.a) $1, p.a, p.b
            FROM unnest($2::bigint[], $3::bigint[]) WITH ORDINALITY p(a,b,ordinal)
            ORDER BY p.a,p.ordinal DESC
            ON CONFLICT ({},source_tag_id) DO UPDATE SET target_tag_id=EXCLUDED.target_tag_id
            WHERE r.target_tag_id<>EXCLUDED.target_tag_id
        )SQL",
			table,
			owner,
			owner );

	return std::format(
		R"SQL(
        INSERT INTO {} ({},{},{})
        SELECT $1,p.a,p.b FROM unnest($2::bigint[], $3::bigint[]) p(a,b)
        ON CONFLICT DO NOTHING
    )SQL",
		table,
		owner,
		rule.first_column,
		rule.second_column );
}

static http::HTTPTask< http::JsonResult< TagUpdateResponse > > changeRules(
	db::DBContext& db,
	http::RequestContext context,
	RelationshipOwner owner,
	const Rule& rule,
	bool create )
{
	const bool shared = owner.set_id.has_value();
	if ( shared == owner.tag_domain_id.has_value() )
		co_return http::Response::error( 400, "Specify exactly one of tag_domain_id or set_id" );

	auto pairs =
		parseRelationshipPairs( context, rule.first_key, rule.second_key, create ? rule.action : std::string_view {} );
	if ( !pairs ) co_return std::move( pairs.error() );

	auto referenced = pairs->first_ids;
	referenced.append_range( pairs->second_ids );
	auto validation = co_await validateRelationshipTags( std::move( referenced ), db );
	if ( !validation ) co_return std::move( validation.error() );

	auto tx = co_await db.transaction();
	db::DBBindings check;
	db::DBBindings bindings;
	if ( shared )
	{
		co_await lockSetEdit( tx );
		check.bind( *owner.set_id );
		bindings.bind( *owner.set_id );
	}
	else
	{
		check.bind( *owner.tag_domain_id );
		bindings.bind( *owner.tag_domain_id );
	}
	const auto exists =
		co_await tx
			.query(
				shared ? "SELECT true FROM tag_relationship_sets WHERE relationship_set_id=$1 FOR KEY SHARE" :
						 "SELECT true FROM tag_domains WHERE tag_domain_id=$1 FOR KEY SHARE",
				std::move( check ) )
			.rows< bool >();
	if ( exists.empty() )
		co_return http::Response::error(
			404, shared ? "Relationship set does not exist" : "Tag domain does not exist" );

	bindings.bind( pairs->first_ids );
	bindings.bind( pairs->second_ids );
	// A popular rule can change millions of mappings before it commits.
	co_await tx.query( "SET LOCAL statement_timeout = '15min'" ).result();
	try
	{
		co_await tx.query( ruleStatement( rule, shared, create ), std::move( bindings ) ).result();
		co_await tx.commit();
	}
	catch ( const db::DBQueryError& e )
	{
		const auto& detail = e.diagnostics();
		if ( detail.sqlstate == "P0001" )
			co_return http::Response::error(
				409, std::format( "Error {} {}: {}", create ? "adding" : "removing", rule.table, detail.message ) );
		throw;
	}
	co_return http::JsonResponse< TagUpdateResponse > {};
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > createTagParents(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< RelationshipOwner > query )
{
	co_return co_await changeRules( db, std::move( context ), query.value, parentRule, true );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > createTagAliases(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< RelationshipOwner > query )
{
	co_return co_await changeRules( db, std::move( context ), query.value, aliasRule, true );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > createTagSiblings(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< RelationshipOwner > query )
{
	co_return co_await changeRules( db, std::move( context ), query.value, siblingRule, true );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeTagParents(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< RelationshipOwner > query )
{
	co_return co_await changeRules( db, std::move( context ), query.value, parentRule, false );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeTagAliases(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< RelationshipOwner > query )
{
	co_return co_await changeRules( db, std::move( context ), query.value, aliasRule, false );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeTagSiblings(
	db::DBContext& db,
	http::RequestContext context,
	http::Query< RelationshipOwner > query )
{
	co_return co_await changeRules( db, std::move( context ), query.value, siblingRule, false );
}

} // namespace idhan::httpapi
