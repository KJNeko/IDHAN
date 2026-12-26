#pragma once

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/CacheStats.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/http/openapi/RouteDocumentation.hpp"
#include "idhan/http/reflection/ReflectedFields.hpp"
#include "idhan/http/reflection/RequestBounds.hpp"
#include "idhan/http/routing/RouteSpec.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::httpapi
{

namespace tag_cache
{
[[nodiscard]] caching::CacheStats existenceStats();
[[nodiscard]] caching::CacheStats metadataStats();

[[nodiscard]] std::string key( std::string_view tag_namespace, std::string_view subtag );
[[nodiscard]] std::string key( NamespaceID namespace_id, std::string_view subtag );
[[nodiscard]] std::string key( std::string_view text );
[[nodiscard]] std::optional< TagID > lookup( const std::string& key );
void insert( std::string key, TagID id );
} // namespace tag_cache

struct[ [= http::SchemaName { "TagDomain" }] ] TagDomainInfo
{
	[[= http::Name { "tag_domain_id" }]][ [= http::Minimum { 1 }] ] TagDomainID id;
	[[= http::Name { "domain_name" }]] std::string name;
};

struct TagDomainCreation
{
	TagDomainInfo domain;
	bool created;
};

[[nodiscard]] runtime::Task< std::optional< TagDomainInfo > > findTagDomain( TagDomainID id, db::DBContext& db );

[[nodiscard]] runtime::Task< std::optional< TagDomainCreation > > ensureTagDomain(
	std::string name,
	db::DBContext& db );

[[nodiscard]] runtime::Task< std::vector< TagDomainInfo > > listTagDomains( db::DBContext& db );

[[nodiscard]] runtime::Task<> lockSetEdit( db::DBTransaction& tx );

[[nodiscard]] runtime::Task< std::expected< void, http::Response > > validateRelationshipTags(
	std::vector< TagID > tag_ids,
	db::DBContext& db );

//! Preserve database exceptions for callers that can retry the operation.
[[nodiscard]] runtime::Task< std::vector< TagID > > resolveTagPairs(
	std::vector< std::pair< std::string, std::string > > tag_pairs,
	db::DBContext& db );

[[nodiscard]] runtime::Task< std::expected< std::vector< TagID >, http::Response > > createTagsFromPairs(
	std::vector< std::pair< std::string, std::string > > tag_pairs,
	db::DBContext& db );

[[nodiscard]] runtime::Task< std::expected< TagID, http::Response > > createTag(
	NamespaceID namespace_id,
	std::string subtag_text,
	db::DBContext& db );

} // namespace idhan::httpapi
