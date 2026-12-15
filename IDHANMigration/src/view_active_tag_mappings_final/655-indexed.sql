CREATE OR REPLACE VIEW active_tag_mappings_final AS
SELECT DISTINCT c.record_id, c.tag_id, c.tag_domain_id
FROM tag_display_candidates c
WHERE (c.tag_domain_id, c.tag_id) NOT IN (SELECT tag_domain_id, target_id FROM tag_suppression_targets)
   OR tag_survives_suppression(c.record_id, c.tag_domain_id, c.tag_id);
