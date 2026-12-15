CREATE OR REPLACE VIEW tag_parent_paths AS
SELECT tag_domain_id, source_id AS child_id, origin_id, target_id AS parent_id
FROM active_tag_paths
WHERE NOT sibling;
