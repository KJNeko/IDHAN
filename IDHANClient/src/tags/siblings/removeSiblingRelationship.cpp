#include "IDHANClient.hpp"

namespace idhan
{

QFuture< void > IDHANClient::removeSiblingRelationship(
	const TagDomainID tag_domain_id,
	const TagID older_id,
	const TagID younger_id )
{
	return removeSiblingRelationship( tag_domain_id, { { older_id, younger_id } } );
}

QFuture< void > IDHANClient::removeSiblingRelationship(
	const TagDomainID tag_domain_id,
	const std::vector< std::pair< TagID, TagID > >& pairs )
{
	return postRelationshipPairs( tag_domain_id, pairs, "/tags/siblings/remove", "older_id", "younger_id" );
}

} // namespace idhan
