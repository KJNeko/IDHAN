#include "IDHANClient.hpp"

namespace idhan
{

QFuture< std::vector< TagID > > IDHANClient::getActiveRecordTags( RecordID record_id, TagDomainID tag_domain_id )
{
	return fetchRecordTagIds( format_ns::format( "/records/{}/tags/active", record_id ), tag_domain_id );
}

} // namespace idhan
