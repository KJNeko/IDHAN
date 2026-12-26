#include "IDHANClient.hpp"

namespace idhan
{

QFuture< void > IDHANClient::removeParentRelationship(
	const TagDomainID tag_domain_id,
	const TagID parent_id,
	const TagID child_id )
{
	return removeParentRelationship( tag_domain_id, { { parent_id, child_id } } );
}

QFuture< void > IDHANClient::removeParentRelationship(
	const TagDomainID tag_domain_id,
	const std::vector< std::pair< TagID, TagID > >& pairs )
{
	return postRelationshipPairs( tag_domain_id, pairs, "/tags/parents/remove", "parent_id", "child_id" );
}

} // namespace idhan
