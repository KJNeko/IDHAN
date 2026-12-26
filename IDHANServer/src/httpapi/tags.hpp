#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "IDHANTypes.hpp"
#include "TagResponses.hpp"
#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/routing/RouteSpec.hpp"
#include "search/SearchFetch.hpp"
#include "tagHelpers.hpp"

namespace idhan::db
{
class DBContext;
}

namespace idhan::httpapi
{

enum class TagCountDisplayType
{
	storage,
	display,
	combined
};

[[nodiscard]] http::HTTPTask< std::vector< SimilarTag > > getSimilarTags(
	db::DBContext& db,
	std::string search_value,
	std::size_t limit,
	bool include_unused,
	TagCountDisplayType display = TagCountDisplayType::display,
	std::vector< TagDomainID > domains = {},
	std::optional< searchfetch::FileScope > files = {} );

struct GetTagInfoFromPathQuery
{
	[[= http::Minimum { 1 }]] std::vector< TagDomainID > tag_domains {};
};

struct GetTagInfoFromQueryQuery
{
	[[= http::Minimum { 1 }]] http::possiblyMissing< TagID > tag_id;
	[[= http::Minimum { 1 }]] http::possiblyMissing< TagID > tag_ids;
	[[= http::Minimum { 1 }]] std::vector< TagDomainID > tag_domains {};
};

struct TagSearchParameters
{
	std::string tag;
};

struct AutocompleteQuery
{
	std::string tag;
	[[= http::Maximum { 256 }]] std::size_t limit { 10 };
	bool include_unused { true };
	[[= http::Minimum { 1 }]] std::vector< TagDomainID > tag_domains {};
	[[= http::Minimum { 1 }]] http::possiblyMissing< TagDomainID > tag_domain;
	TagCountDisplayType tag_display_type { TagCountDisplayType::display };
};

struct[ [= http::SchemaName { "CreateTagInput" }] ] CreateTagsFromRequestBodyElement
{
	[[= http::Name { "namespace" }]] std::string tag_namespace;
	std::string subtag;
};

struct[ [= http::SchemaName { "CreateTagDomainInput" }] ] CreateTagDomainBody
{
	std::string name;
};

struct[ [= http::SchemaName { "CreateTagParentInput" }] ] CreateTagParentsBodyElement
{
	[[= http::Minimum { 1 }]] TagID child_id;
	[[= http::Minimum { 1 }]] TagID parent_id;
};

struct[ [= http::SchemaName { "CreateTagAliasInput" }] ] CreateTagAliasesBodyElement
{
	[[= http::Minimum { 1 }]] TagID alias_id;
	[[= http::Minimum { 1 }]] TagID aliased_id;
};

struct[ [= http::SchemaName { "TagSiblingInput" }] ] TagSiblingInput
{
	[[= http::Minimum { 1 }]] TagID older_id;
	[[= http::Minimum { 1 }]] TagID younger_id;
};

struct[ [= http::SchemaName { "RemoveTagParentInput" }] ] RemoveTagParentsBodyElement
{
	[[= http::Minimum { 1 }]] TagID child_id;
	[[= http::Minimum { 1 }]] TagID parent_id;
};

struct[ [= http::SchemaName { "RemoveTagAliasInput" }] ] RemoveTagAliasesBodyElement
{
	[[= http::Minimum { 1 }]] TagID alias_id;
	[[= http::Minimum { 1 }]] TagID aliased_id;
};

struct RelationshipOwner
{
	[[= http::Minimum { 1 }]] http::possiblyMissing< TagDomainID > tag_domain_id;
	[[= http::Minimum { 1 }]] http::possiblyMissing< Integer > set_id;
};

struct RelationshipSetQuery
{
	[[= http::Minimum { 1 }]] http::possiblyMissing< TagDomainID > tag_domain_id;
};

struct DirectRelationshipsQuery
{
	bool domain_only { false };
};

struct RelationshipSetName
{
	std::string name;
};

struct RelationshipSetSelection
{
	[[= http::Minimum { 1 }]] std::vector< Integer > set_ids;
};

struct RelationshipSetResponse
{
	Integer set_id;
	std::string name;
};

struct RelationshipSetInfo
{
	Integer set_id;
	std::string name;
	bool applied;
	bool subscribed; // Legacy wire field for older clients.
};

struct TagRelationshipPair
{
	TagID source_id;
	std::string source_text;
	TagID target_id;
	std::string target_text;
};

struct RelationshipPreviewQuery
{
	[[= http::Minimum { 1 }]] TagDomainID tag_domain_id;
	[[= http::Minimum { 1 }]] std::vector< Integer > set_ids {};
	[[= http::Minimum { 1 }]] std::vector< TagID > tag_ids {};
	bool inspect { false };
	[[= http::Minimum { 0 }]] Integer offset { 0 };
};

struct RelationshipStep
{
	std::string kind;
	TagID tag_id;
	std::string tag_text;
	TagID related_id;
	std::string related_text;
	Integer set_id;
	std::string stage;
};

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/relationships/sets"}]]
[[= http::Group{"Tags"}]]
[[= http::Description{"List shared relationship sets. Supply tag_domain_id to mark applied sets. The legacy subscribed field mirrors applied."}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< std::vector< RelationshipSetInfo > > > listRelationshipSets( db::DBContext& db, http::Query< RelationshipSetQuery > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/relationships/sets/create"}]]
[[= http::Group{"Tags"}]]
[[= http::Input< RelationshipSetName > {}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Create a named shared relationship set."}]]
http::HTTPTask< http::JsonResult< RelationshipSetResponse > > createRelationshipSet( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/relationships/sets/{set_id}/rename"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< Integer > >{"set_id"}]]
[[= http::Input< RelationshipSetName > {}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Rename a shared set without changing its assignments."}]]
http::HTTPTask< http::JsonResult< RelationshipSetResponse > > renameRelationshipSet( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::DELETE, "/tags/relationships/sets/{set_id}/delete"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< Integer > >{"set_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Delete an unused set and its rules. Detach it from all domains first."}]]
http::HTTPTask< http::JsonResult< TagUpdateResponse > > deleteRelationshipSet( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/relationships/sets/{set_id}/tags/{tag_id}"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< Integer > >{"set_id"}]]
[[= http::Validation< http::validation::PositiveInteger< TagID > >{"tag_id"}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Description{"Read direct relationships in one set, including sets not yet applied."}]]
http::HTTPTask< http::JsonResult< TagRelationshipsResponse > > getSetTagRelationships( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/domain/{tag_domain_id}/sets/add"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< TagDomainID > >{"tag_domain_id"}]]
[[= http::Input< RelationshipSetSelection > {}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Apply 1–128 set IDs together. Duplicate assignments are ignored. Invalid merges return 409 without publishing changes."}]]
http::HTTPTask< http::JsonResult< TagUpdateResponse > > addDomainSets( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/domain/{tag_domain_id}/sets/remove"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< TagDomainID > >{"tag_domain_id"}]]
[[= http::Input< RelationshipSetSelection > {}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Detach 1–128 set IDs together without deleting rules. Already detached sets are ignored."}]]
http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeDomainSets( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/relationships/domains/{domain_id}/aliases"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< TagDomainID > >{"domain_id"}]]
[[= http::Description{"List all direct aliases owned by this domain, from alias to final tag."}]]
http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listDomainTagAliases( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/relationships/domains/{domain_id}/parents"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< TagDomainID > >{"domain_id"}]]
[[= http::Description{"List all direct parents owned by this domain, from child to parent."}]]
http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listDomainTagParents( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/relationships/domains/{domain_id}/siblings"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< TagDomainID > >{"domain_id"}]]
[[= http::Description{"List all direct siblings owned by this domain, from suppressing to suppressed tag."}]]
http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listDomainTagSiblings( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/relationships/sets/{set_id}/aliases"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< Integer > >{"set_id"}]]
[[= http::Description{"List all direct aliases owned by this set, from alias to final tag."}]]
http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listSetTagAliases( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/relationships/sets/{set_id}/parents"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< Integer > >{"set_id"}]]
[[= http::Description{"List all direct parents owned by this set, from child to parent."}]]
http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listSetTagParents( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/relationships/sets/{set_id}/siblings"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< Integer > >{"set_id"}]]
[[= http::Description{"List all direct siblings owned by this set, from suppressing to suppressed tag."}]]
http::HTTPTask< http::JsonResult< std::vector< TagRelationshipPair > > > listSetTagSiblings( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/relationships/preview"}]]
[[= http::Group{"Tags"}]]
[[= http::Description{"Preview 1–64 input tags using domain rules and exactly the selected set_ids (up to 128). Inspect mode returns 500 direct edges touching one tag starting at offset, plus one lookahead edge if more exist. Set ID zero denotes domain rules in inspect mode. No changes are published."}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< std::vector< RelationshipStep > > > previewRelationships( db::DBContext& db, http::Query< RelationshipPreviewQuery > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/{tag_id}/info"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< TagID > >{"tag_id"}]]
[[= http::Description{"Read tag text and usage counts, optionally restricted to tag_domains."}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< TagInfoResponse > > getTagInfoFromPath( db::DBContext& db, http::RequestContext context, http::Query< GetTagInfoFromPathQuery > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/info"}]]
[[= http::Group{"Tags"}]]
[[= http::Description{"Read a single tag using tag_id or the legacy tag_ids parameter, with optional tag_domains."}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< TagInfoResponse > > getTagInfoFromQuery( db::DBContext& db, http::Query< GetTagInfoFromQueryQuery > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/{domain_id}/{tag_id}/relationships"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< TagDomainID > >{"domain_id"}]]
[[= http::Validation< http::validation::PositiveInteger< TagID > >{"tag_id"}]]
[[= http::Description{"List direct rules from the domain and its applied sets. Use domain_only=true to exclude set rules."}]]
http::HTTPTask< http::JsonResult< TagRelationshipsResponse > > getTagRelationships( db::DBContext& db, http::RequestContext context, http::Query< DirectRelationshipsQuery > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/search"}]]
[[= http::Group{"Tags"}]]
[[= http::Description{"Look up the exact normalized tag text supplied by the required tag parameter. If multiple tags share that text, return the lowest tag ID. Missing tags return found=false without tag_id."}]]
http::HTTPTask< http::JsonResult< TagSearchResponse > > searchNativeTags( db::DBContext& db, http::Query< TagSearchParameters > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/autocomplete"}]]
[[= http::Group{"Tags"}]]
[[= http::Description{"Search matching tags with usage counts and similarity. One or two characters match the start of a tag or subtag. Longer searches match substrings. The tag parameter is required; limit defaults to 10 and values above 256 are rejected with status 400. tag_domains selects domains; tag_domain is its legacy singular form. Set tag_display_type=combined to use the larger of storage and display counts. With include_unused=false, either count qualifies."}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< std::vector< SimilarTag > > > autocomplete( db::DBContext& db, http::Query< AutocompleteQuery > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/lookup"}]]
[[= http::Group{"Tags"}]]
[[= http::Description{"Look up namespace/subtag pairs in input order. Return zero for missing IDs without creating anything."}]]
[[= http::Output< http::ErrorResponse >{400}]]
http::HTTPTask< http::JsonResult< std::vector< TagID > > > lookupTags( db::DBContext& db, http::JsonBody< std::vector< CreateTagsFromRequestBodyElement > > body );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/create"}]]
[[= http::Group{"Tags"}]]
[[= http::Input< std::vector< CreateTagsFromRequestBodyElement > > {}]]
[[= http::Description{"Create tags from namespace/subtag pairs and return their IDs in request order."}]]
http::HTTPTask< http::JsonResult< std::vector< CreatedTagResponse > > > createTagsFromRequest( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/domain/create"}]]
[[= http::Group{"Tags"}]]
[[= http::Input< CreateTagDomainBody > {}]]
[[= http::Output< TagDomainInfo >{409}]]
[[= http::Description{"Create a tag domain. An existing domain name returns the same domain representation with status 409."}]]
http::HTTPTask< http::JsonResult< TagDomainInfo > > createTagDomain( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/domain/list"}]]
[[= http::Group{"Tags"}]]
[[= http::Description{"List available tag domains."}]]
http::HTTPTask< http::JsonResult< std::vector< TagDomainInfo > > > getTagDomains( db::DBContext& db, [[maybe_unused]] http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::GET, "/tags/domain/{tag_domain_id}/info"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< TagDomainID > >{"tag_domain_id"}]]
[[= http::Description{"Read a tag domain by ID."}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< TagDomainInfo > > getTagDomainInfo( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::DELETE, "/tags/domain/{tag_domain_id}/delete"}]]
[[= http::Group{"Tags"}]]
[[= http::Validation< http::validation::PositiveInteger< TagDomainID > >{"tag_domain_id"}]]
[[= http::Description{"Delete a tag domain and return its ID."}]]
[[= http::Output< http::ErrorResponse >{404}]]
http::HTTPTask< http::JsonResult< DeletedTagDomainResponse > > deleteTagDomain( db::DBContext& db, http::RequestContext context );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/parents/create"}]]
[[= http::Group{"Tags"}]]
[[= http::Input< std::vector< CreateTagParentsBodyElement > > {}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Specify exactly one of tag_domain_id or set_id. Add parent/child pairs. Existing pairs are ignored; cycles return 409."}]]
http::HTTPTask< http::JsonResult< TagUpdateResponse > > createTagParents( db::DBContext& db, http::RequestContext context, http::Query< RelationshipOwner > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/alias/create"}]]
[[= http::Group{"Tags"}]]
[[= http::Input< std::vector< CreateTagAliasesBodyElement > > {}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Specify exactly one of tag_domain_id or set_id. Add aliased/alias pairs. A new target replaces the alias in that graph. Competing targets in merged sets and cycles return 409."}]]
http::HTTPTask< http::JsonResult< TagUpdateResponse > > createTagAliases( db::DBContext& db, http::RequestContext context, http::Query< RelationshipOwner > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/siblings/create"}]]
[[= http::Group{"Tags"}]]
[[= http::Input< std::vector< TagSiblingInput > > {}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Specify exactly one of tag_domain_id or set_id. Older tags suppress present younger tags transitively. Cycles return 409."}]]
http::HTTPTask< http::JsonResult< TagUpdateResponse > > createTagSiblings( db::DBContext& db, http::RequestContext context, http::Query< RelationshipOwner > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/parents/remove"}]]
[[= http::Group{"Tags"}]]
[[= http::Input< std::vector< RemoveTagParentsBodyElement > > {}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Specify exactly one of tag_domain_id or set_id. Remove parent/child pairs."}]]
http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeTagParents( db::DBContext& db, http::RequestContext context, http::Query< RelationshipOwner > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/siblings/remove"}]]
[[= http::Group{"Tags"}]]
[[= http::Input< std::vector< TagSiblingInput > > {}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Specify exactly one of tag_domain_id or set_id. Remove direct older/younger pairs."}]]
http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeTagSiblings( db::DBContext& db, http::RequestContext context, http::Query< RelationshipOwner > query );
// clang-format on

// clang-format off
[[= http::Endpoint{proxygen::HTTPMethod::POST, "/tags/alias/remove"}]]
[[= http::Group{"Tags"}]]
[[= http::Input< std::vector< RemoveTagAliasesBodyElement > > {}]]
[[= http::Output< http::ErrorResponse >{404}]]
[[= http::Output< http::ErrorResponse >{409}]]
[[= http::Description{"Specify exactly one of tag_domain_id or set_id. Remove aliased/alias pairs."}]]
http::HTTPTask< http::JsonResult< TagUpdateResponse > > removeTagAliases( db::DBContext& db, http::RequestContext context, http::Query< RelationshipOwner > query );
// clang-format on

} // namespace idhan::httpapi
