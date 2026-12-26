#include "IDHANClient.hpp"

namespace idhan
{

QFuture< void > IDHANClient::removeAliasRelationship(
	const TagDomainID tag_domain_id,
	const TagID aliased_id,
	const TagID alias_id )
{
	return removeAliasRelationship( tag_domain_id, { { aliased_id, alias_id } } );
}

QFuture< void > IDHANClient::removeAliasRelationship(
	const TagDomainID tag_domain_id,
	const std::vector< std::pair< TagID, TagID > >& pairs )
{
	return postRelationshipPairs( tag_domain_id, pairs, "/tags/alias/remove", "aliased_id", "alias_id" );
}

} // namespace idhan
