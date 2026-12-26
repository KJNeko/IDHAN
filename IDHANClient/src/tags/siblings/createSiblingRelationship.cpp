#include "IDHANClient.hpp"

namespace idhan
{

QFuture< void > IDHANClient::createSiblingRelationship(
	const TagDomainID tag_domain_id,
	const TagID older_id,
	const TagID younger_id )
{
	return createSiblingRelationship( tag_domain_id, { { older_id, younger_id } } );
}

QFuture< void > IDHANClient::createSiblingRelationship(
	const TagDomainID tag_domain_id,
	const std::vector< std::pair< TagID, TagID > >& pairs )
{
	return postRelationshipPairs( tag_domain_id, pairs, "/tags/siblings/create", "older_id", "younger_id" );
}

} // namespace idhan
