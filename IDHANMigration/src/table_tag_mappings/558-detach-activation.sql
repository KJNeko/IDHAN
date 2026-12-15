-- The migration runner uses pqxx::nontransaction. Keep this entire cutover,
-- including migration bookkeeping, in one transaction until the final view.
BEGIN;
LOCK TABLE tag_domains, tag_aliases, tag_parents, tag_siblings, tag_mappings, file_info
    IN ACCESS EXCLUSIVE MODE;
DROP TRIGGER trg_tag_mappings_after_insert ON tag_mappings;
