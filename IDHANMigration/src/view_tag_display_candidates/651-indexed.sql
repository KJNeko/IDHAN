-- Separate the four ways to reach a visible tag so the planner can start
-- at either index on present_tag_mappings. Deduplicate after expansion.
CREATE VIEW tag_display_candidates AS
SELECT m.record_id, m.tag_id, m.tag_domain_id
FROM present_tag_mappings m
WHERE NOT EXISTS (SELECT
                  FROM active_tag_aliases a
                  WHERE a.tag_domain_id = m.tag_domain_id
                    AND a.source_id = m.tag_id)
UNION ALL
SELECT m.record_id, a.target_id, m.tag_domain_id
FROM present_tag_mappings m
         JOIN active_tag_aliases a
              ON a.tag_domain_id = m.tag_domain_id AND a.source_id = m.tag_id
UNION ALL
SELECT m.record_id, p.target_id, m.tag_domain_id
FROM present_tag_mappings m
         JOIN active_tag_paths p
              ON p.tag_domain_id = m.tag_domain_id AND p.source_id = m.tag_id
WHERE NOT p.sibling
UNION ALL
SELECT m.record_id, p.target_id, m.tag_domain_id
FROM present_tag_mappings m
         JOIN active_tag_aliases a
              ON a.tag_domain_id = m.tag_domain_id AND a.source_id = m.tag_id
         JOIN active_tag_paths p ON p.tag_domain_id = a.tag_domain_id AND p.source_id = a.target_id
WHERE NOT p.sibling;
