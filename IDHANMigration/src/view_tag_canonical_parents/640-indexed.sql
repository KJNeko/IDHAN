CREATE OR REPLACE VIEW tag_canonical_parents AS
SELECT tag_domain_id, source_id AS child_id, target_id AS parent_id
FROM active_tag_edges
WHERE NOT sibling;
