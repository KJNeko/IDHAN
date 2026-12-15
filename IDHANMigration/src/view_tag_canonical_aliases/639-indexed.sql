CREATE OR REPLACE VIEW tag_canonical_aliases AS
SELECT tag_domain_id, source_id, target_id
FROM active_tag_aliases;
