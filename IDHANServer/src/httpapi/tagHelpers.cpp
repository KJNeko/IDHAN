#include "tagHelpers.hpp"

#include <format>
#include <unordered_map>

#include "db/LookupCaches.hpp"
#include "helpers.hpp"
#include "idhan/LRUSet.hpp"

namespace idhan::httpapi
{

static auto& existingTags()
{
	// Tag rows outlive domain and relationship deletion. Never cache missing IDs.
	static caching::LRUSet< TagID > ids { db::cache::budget( "tag_exists_kb", 16384 ) };
	return ids;
}

namespace tag_cache
{
caching::CacheStats existenceStats()
{
	return existingTags().stats();
}

// Keep the three SQL lookup forms distinct. Either part of a pair can contain a colon.
std::string key( const std::string_view tag_namespace, const std::string_view subtag )
{
	return std::format( "p{}:{}{}", tag_namespace.size(), tag_namespace, subtag );
}

std::string key( const NamespaceID namespace_id, const std::string_view subtag )
{
	return std::format( "i{}:{}", namespace_id, subtag );
}

std::string key( const std::string_view text )
{
	return std::format( "t{}", text );
}

std::optional< TagID > lookup( const std::string& key )
{
	return db::cache::tagIds().lookup( key );
}

void insert( std::string key, const TagID id )
{
	db::cache::tagIds().insert( std::move( key ), id );
}
} // namespace tag_cache

runtime::Task< std::optional< TagDomainInfo > > findTagDomain( const TagDomainID id, db::DBContext& db )
{
	auto& domains { db::cache::tagDomains() };
	if ( auto name { domains.lookup( id ) } ) co_return TagDomainInfo { id, std::move( *name ) };

	const auto generation { domains.generation() };
	db::DBBindings bindings {};
	bindings.bind( id );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    tag_domain_id,
					    domain_name
					FROM tag_domains
					WHERE tag_domain_id = $1
				)SQL",
				std::move( bindings ) )
			.rows< TagDomainID, std::string >()
	};

	if ( rows.empty() ) co_return std::nullopt;

	const auto& [ domain_id, domain_name ] { rows.row( 0 ) };
	domains.insert( domain_id, domain_name, generation );
	co_return TagDomainInfo { .id = domain_id, .name = domain_name };
}

runtime::Task< std::optional< TagDomainCreation > > ensureTagDomain( std::string name, db::DBContext& db )
{
	db::DBBindings bindings {};
	bindings.bind( std::move( name ) );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					-- Repeated lookups must not consume the SMALLSERIAL domain IDs.
					WITH existing AS (
					    SELECT tag_domain_id, domain_name FROM tag_domains WHERE domain_name = $1
					), saved AS (
					    INSERT INTO tag_domains (domain_name)
					    SELECT $1 WHERE NOT EXISTS (SELECT 1 FROM existing)
					    ON CONFLICT (domain_name) DO UPDATE SET tag_domain_id = tag_domains.tag_domain_id
					    RETURNING tag_domain_id, domain_name, OLD.tag_domain_id IS NULL AS created
					)
					SELECT tag_domain_id, domain_name, false FROM existing
					UNION ALL
					SELECT tag_domain_id, domain_name, created FROM saved
				)SQL",
				std::move( bindings ) )
			.rows< TagDomainID, std::string, bool >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	auto [ id, saved_name, created ] { rows.row( 0 ) };
	co_return TagDomainCreation { { id, std::move( saved_name ) }, created };
}

runtime::Task< std::vector< TagDomainInfo > > listTagDomains( db::DBContext& db )
{
	const auto rows{
		co_await db
				 .query(
					 //language=postgresql
					 R"SQL(
					SELECT
					    tag_domain_id,
					    domain_name
					FROM tag_domains
					ORDER BY
					    tag_domain_id
				)SQL" )
				 .rows< TagDomainID, std::string >()
	};

	std::vector< TagDomainInfo > domains {};
	domains.reserve( rows.size() );

	for ( const auto& [ domain_id, domain_name ] : rows ) domains.push_back( TagDomainInfo { domain_id, domain_name } );

	co_return domains;
}

runtime::Task< std::expected< void, http::Response > > validateRelationshipIds(
	const TagDomainID tag_domain_id,
	std::vector< TagID > tag_ids,
	db::DBContext& db )
{
	if ( tag_domain_id <= 0 )
		co_return std::unexpected( http::Response::error( 400, "tag_domain_id must be positive" ) );

	for ( const auto tag_id : tag_ids )
		if ( tag_id <= 0 )
			co_return std::unexpected( http::Response::error( 400, "Tag IDs must be positive integers" ) );

	const auto domain { co_await findTagDomain( tag_domain_id, db ) };
	if ( !domain )
		co_return std::unexpected(
			http::Response::error( 404, std::format( "Tag domain {} does not exist", tag_domain_id ) ) );

	deduplicateIds( tag_ids );
	existingTags().removeKnown( tag_ids );
	if ( tag_ids.empty() ) co_return {};

	db::DBBindings bindings {};
	bindings.bind( tag_ids );

	const auto rows {
		co_await db
				 .query(
					 //language=postgresql
					 R"SQL(
					SELECT input.tag_id
					FROM unnest($1::INTEGER[]) AS input(tag_id)
					WHERE NOT EXISTS (SELECT 1 FROM tags WHERE tags.tag_id = input.tag_id)
					ORDER BY input.tag_id
					LIMIT 1
				)SQL",
					 std::move( bindings ) )
				 .rows< TagID >()
	};

	if ( !rows.empty() )
	{
		const auto& [ missing_id ] { rows.row( 0 ) };
		co_return std::unexpected( http::Response::error( 404, std::format( "Tag {} does not exist", missing_id ) ) );
	}

	existingTags().insertAll( tag_ids );
	co_return {};
}

runtime::Task< std::expected< std::vector< TagID >, http::Response > > createTagsFromPairs(
	std::vector< std::pair< std::string, std::string > > tag_pairs,
	db::DBContext& db )
{
	if ( tag_pairs.empty() ) co_return std::unexpected( http::Response::error( 400, "No tags to create" ) );

	std::vector< TagID > tag_ids( tag_pairs.size() );
	std::unordered_map< std::string, std::size_t > first_missing;
	std::vector< std::pair< std::size_t, std::size_t > > duplicates;
	std::vector< std::size_t > missing;
	std::vector< std::string > namespaces;
	std::vector< std::string > subtags;
	for ( std::size_t i = 0; i < tag_pairs.size(); ++i )
	{
		auto& [ tag_namespace, subtag ] { tag_pairs[ i ] };
		auto key { tag_cache::key( tag_namespace, subtag ) };
		if ( const auto id { tag_cache::lookup( key ) } )
		{
			tag_ids[ i ] = *id;
			continue;
		}

		const auto [ first, inserted ] { first_missing.try_emplace( std::move( key ), i ) };
		if ( !inserted )
		{
			duplicates.emplace_back( i, first->second );
			continue;
		}

		missing.push_back( i );
		namespaces.push_back( std::move( tag_namespace ) );
		subtags.push_back( std::move( subtag ) );
	}

	if ( missing.empty() ) co_return tag_ids;

	db::DBBindings bindings {};
	bindings.bind( namespaces );
	bindings.bind( subtags );

	try
	{
		const auto rows {
			co_await db
					 .query(
						 //language=postgresql
						 R"SQL(
						SELECT
						    tag_id
						FROM createBatchTags ($1, $2)
					)SQL",
						 std::move( bindings ) )
					 .rows< TagID >()
		};

		if ( rows.size() != missing.size() )
			co_return std::unexpected(
				http::Response::error(
					500,
					std::format(
						"Failed to create tags. Count mismatch: expected {} got {}", missing.size(), rows.size() ) ) );

		std::size_t row {};
		for ( const auto& [ tag_id ] : rows )
		{
			if ( tag_id <= 0 )
				co_return std::unexpected(
					http::Response::error(
						500, std::format( "Failed to create tag, got {}. Expected tag_id > 0", tag_id ) ) );

			tag_ids[ missing[ row++ ] ] = tag_id;
		}

		for ( const auto& [ key, index ] : first_missing ) tag_cache::insert( key, tag_ids[ index ] );
		for ( const auto& [ index, first ] : duplicates ) tag_ids[ index ] = tag_ids[ first ];

		existingTags().insertAll( tag_ids );
		co_return tag_ids;
	}
	catch ( const std::exception& e )
	{
		co_return std::unexpected( http::Response::error( 500, std::format( "Failed to create tags: {}", e.what() ) ) );
	}
}

runtime::Task< std::expected< TagID, http::Response > > createTag(
	const NamespaceID namespace_id,
	std::string subtag_text,
	db::DBContext& db )
{
	auto key { tag_cache::key( namespace_id, subtag_text ) };
	if ( const auto id { tag_cache::lookup( key ) } ) co_return *id;

	// A previous text-based lookup may already have resolved this pair.
	if ( const auto name { db::cache::namespaceNames().lookup( namespace_id ) } )
	{
		if ( const auto id { tag_cache::lookup( tag_cache::key( *name, subtag_text ) ) } )
		{
			tag_cache::insert( std::move( key ), *id );
			co_return *id;
		}
	}

	db::DBBindings bindings {};
	bindings.bind( namespace_id );
	bindings.bind( subtag_text );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					WITH existing AS (
					    SELECT tag_id FROM tags
					    WHERE namespace_id = $1 AND subtag_text = fold_tag_text($2)
					), saved AS (
					    INSERT INTO tags (namespace_id, subtag_text)
					    SELECT $1, $2 WHERE NOT EXISTS (SELECT 1 FROM existing)
					    ON CONFLICT (namespace_id, subtag_text) DO UPDATE SET tag_id = tags.tag_id
					    RETURNING tag_id
					)
					SELECT tag_id FROM existing
					UNION ALL
					SELECT tag_id FROM saved
				)SQL",
				std::move( bindings ) )
			.rows< TagID >()
	};

	if ( rows.empty() )
		co_return std::unexpected(
			http::Response::error( 500, std::format( "Failed to create tag: {}:{}", namespace_id, subtag_text ) ) );

	const auto id { std::get< 0 >( rows.row( 0 ) ) };
	tag_cache::insert( std::move( key ), id );
	existingTags().insert( id );
	co_return id;
}

} // namespace idhan::httpapi
