#include <simdjson.h>

#include "idValidation.hpp"
#include "idhan/db/DBError.hpp"
#include "jsonBody.hpp"
#include "tags.hpp"

namespace idhan::httpapi
{

http::HTTPTask< http::JsonResult< std::vector< RelationshipSetInfo > > > listRelationshipSets(
	db::DBContext& db,
	http::Query< RelationshipSetQuery > query )
{
	const auto domain = query.value.tag_domain_id;
	if ( domain && !( co_await findTagDomain( *domain, db ) ) )
		co_return http::Response::error( 404, "Tag domain does not exist" );

	db::DBBindings bindings;
	bindings.bind( domain.value_or( 0 ) );
	const auto rows =
		co_await db
			.query(
				R"SQL(
        SELECT s.relationship_set_id, s.name, d.tag_domain_id IS NOT NULL
        FROM tag_relationship_sets s LEFT JOIN tag_relationship_set_domains d
          ON d.relationship_set_id=s.relationship_set_id AND d.tag_domain_id=$1
        ORDER BY s.name, s.relationship_set_id
    )SQL",
				std::move( bindings ) )
			.rows< Integer, std::string, bool >();

	std::vector< RelationshipSetInfo > sets;
	for ( const auto& [ id, name, applied ] : rows ) sets.push_back( { id, name, applied, applied } );
	co_return http::JsonResponse< std::vector< RelationshipSetInfo > > { std::move( sets ) };
}

static http::HTTPTask< http::JsonResult< RelationshipSetResponse > > saveSetName(
	db::DBContext& db,
	http::RequestContext context,
	std::optional< Integer > set_id )
{
	auto body = readValidatedJsonBody( context );
	if ( !body ) co_return std::move( body.error() );
	simdjson::dom::parser parser;
	std::string_view name;
	if ( parser.parse( *body )[ "name" ].get( name ) != simdjson::SUCCESS
	     || name.find_first_not_of( " \t\r\n" ) == std::string_view::npos || name.contains( '\0' ) )
		co_return http::Response::error( 400, "Expected a non-empty set name" );

	db::DBBindings bindings;
	bindings.bind( std::string { name } );
	if ( set_id ) bindings.bind( *set_id );
	try
	{
		const auto rows =
			co_await db
				.query(
					set_id ?
						"UPDATE tag_relationship_sets SET name=$1 WHERE relationship_set_id=$2 RETURNING relationship_set_id,name" :
						"INSERT INTO tag_relationship_sets(name) VALUES($1) RETURNING relationship_set_id,name",
					std::move( bindings ) )
				.rows< Integer, std::string >();
		if ( rows.empty() ) co_return http::Response::error( 404, "Relationship set does not exist" );
		const auto& [ id, saved ] = rows.row( 0 );
		co_return http::JsonResponse< RelationshipSetResponse > { { id, saved } };
	}
	catch ( const db::DBConstraintError& e )
	{
		if ( e.diagnostics().sqlstate == "23505" )
			co_return http::Response::error( 409, "Relationship set name already exists" );
		throw;
	}
}

http::HTTPTask< http::JsonResult< RelationshipSetResponse > > createRelationshipSet(
	db::DBContext& db,
	http::RequestContext context )
{
	co_return co_await saveSetName( db, std::move( context ), std::nullopt );
}

http::HTTPTask< http::JsonResult< RelationshipSetResponse > > renameRelationshipSet(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto id = context.parameters().scalar< Integer >( "set_id" );
	if ( !id ) co_return http::Response::error( 400, id.error().message );
	co_return co_await saveSetName( db, std::move( context ), *id );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > deleteRelationshipSet(
	db::DBContext& db,
	http::RequestContext context )
{
	const auto id = context.parameters().scalar< Integer >( "set_id" );
	if ( !id ) co_return http::Response::error( 400, id.error().message );
	auto tx = co_await db.transaction();
	co_await lockSetEdit( tx );

	db::DBBindings check;
	check.bind( *id );
	const auto used =
		co_await tx
			.query(
				"SELECT tag_domain_id FROM tag_relationship_set_domains WHERE relationship_set_id=$1 LIMIT 1",
				std::move( check ) )
			.rows< TagDomainID >();
	if ( !used.empty() ) co_return http::Response::error( 409, "Remove this set from all domains before deleting it" );

	db::DBBindings bindings;
	bindings.bind( *id );
	const auto removed =
		co_await tx
			.query(
				"DELETE FROM tag_relationship_sets WHERE relationship_set_id=$1 RETURNING relationship_set_id",
				std::move( bindings ) )
			.rows< Integer >();
	if ( removed.empty() ) co_return http::Response::error( 404, "Relationship set does not exist" );
	co_await tx.commit();
	co_return http::JsonResponse< TagUpdateResponse > {};
}

static http::HTTPTask< http::JsonResult< TagUpdateResponse > > changeDomainSets(
	db::DBContext& db,
	http::RequestContext context,
	bool add )
{
	const auto domain = context.parameters().scalar< TagDomainID >( "tag_domain_id" );
	if ( !domain ) co_return http::Response::error( 400, domain.error().message );
	auto body = readValidatedJsonBody( context );
	if ( !body ) co_return std::move( body.error() );
	simdjson::dom::parser parser;
	simdjson::dom::array ids;
	if ( parser.parse( *body )[ "set_ids" ].get( ids ) != simdjson::SUCCESS || ids.size() == 0 || ids.size() > 128 )
		co_return http::Response::error( 400, "Supply 1–128 set_ids" );

	std::vector< Integer > selection;
	for ( auto item : ids )
	{
		auto id = parsePositiveId< Integer >( item, "set_id" );
		if ( !id ) co_return std::move( id.error() );
		selection.push_back( *id );
	}

	auto tx = co_await db.transaction();
	// Domain deletion takes the row lock before cascading to assignments.
	db::DBBindings domain_check;
	domain_check.bind( *domain );
	const auto found =
		co_await tx
			.query(
				"SELECT tag_domain_id FROM tag_domains WHERE tag_domain_id=$1 FOR KEY SHARE",
				std::move( domain_check ) )
			.rows< TagDomainID >();
	if ( found.empty() ) co_return http::Response::error( 404, "Tag domain does not exist" );

	co_await lockSetEdit( tx );
	db::DBBindings check;
	check.bind( selection );
	const auto missing =
		co_await tx
			.query(
				"SELECT unnest($1::integer[]) EXCEPT SELECT relationship_set_id FROM tag_relationship_sets",
				std::move( check ) )
			.rows< Integer >();
	if ( !missing.empty() ) co_return http::Response::error( 404, "Relationship set does not exist" );

	// One statement lets the graph trigger validate the entire selection once.
	db::DBBindings bindings;
	bindings.bind( *domain );
	bindings.bind( selection );
	co_await tx.query( "SET LOCAL statement_timeout = '15min'" ).result();
	try
	{
		co_await tx
			.query(
				add ? R"SQL(
            INSERT INTO tag_relationship_set_domains(tag_domain_id,relationship_set_id)
            SELECT $1, unnest($2::integer[]) ON CONFLICT DO NOTHING
        )SQL" :
					  R"SQL(
            DELETE FROM tag_relationship_set_domains
            WHERE tag_domain_id=$1 AND relationship_set_id=ANY($2::integer[])
        )SQL",
				std::move( bindings ) )
			.result();
		co_await tx.commit();
	}
	catch ( const db::DBQueryError& e )
	{
		const auto& detail = e.diagnostics();
		if ( detail.sqlstate == "P0001" ) co_return http::Response::error( 409, detail.message );
		throw;
	}
	co_return http::JsonResponse< TagUpdateResponse > {};
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > addDomainSets( db::DBContext& db, http::RequestContext context )
{
	co_return co_await changeDomainSets( db, std::move( context ), true );
}

http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeDomainSets(
	db::DBContext& db,
	http::RequestContext context )
{
	co_return co_await changeDomainSets( db, std::move( context ), false );
}

} // namespace idhan::httpapi
