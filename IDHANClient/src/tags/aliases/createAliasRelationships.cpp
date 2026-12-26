#include "IDHANClient.hpp"

namespace idhan
{

QFuture< void > IDHANClient::createAliasRelationship(
	const TagDomainID tag_domain_id,
	const TagID aliased_id,
	const TagID alias_id )
{
	return createAliasRelationship( tag_domain_id, { { aliased_id, alias_id } } );
}

QFuture< void > IDHANClient::createAliasRelationship(
	const TagDomainID tag_domain_id,
	const std::vector< std::pair< TagID, TagID > >& pairs )
{
	// A cycle can be recovered by retrying the valid pairs. Keep the exception
	// so the caller can decide how to handle the rejected transaction.
	const auto logFailure = []( const std::string& message )
	{
		if ( message.contains( "Cycle detected" ) )
			logging::warn( "{}", message );
		else
			logging::error( "{}", message );
	};
	return postRelationshipPairs( tag_domain_id, pairs, "/tags/alias/create", "aliased_id", "alias_id", logFailure );
}

} // namespace idhan
