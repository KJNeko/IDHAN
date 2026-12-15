#include "IDHANClient.hpp"

namespace idhan
{

QFuture< void > IDHANClient::createParentRelationship(
	const TagDomainID tag_domain_id,
	const TagID parent_id,
	const TagID child_id )
{
	return createParentRelationship( tag_domain_id, { { parent_id, child_id } } );
}

QFuture< void > IDHANClient::createParentRelationship(
	const TagDomainID tag_domain_id,
	const std::vector< std::pair< TagID, TagID > >& pairs )
{
	return postRelationshipPairs( tag_domain_id, pairs, "/tags/parents/create", "parent_id", "child_id" );
}

} // namespace idhan
