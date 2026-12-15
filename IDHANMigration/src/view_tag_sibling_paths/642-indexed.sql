CREATE OR REPLACE VIEW tag_sibling_paths AS
SELECT tag_domain_id, source_id AS older_id, target_id AS younger_id
FROM active_tag_paths
WHERE sibling;
COMMIT;
