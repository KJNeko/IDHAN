-- Only younger siblings and parents they could support need record-level resolution.
CREATE VIEW tag_suppression_targets AS
SELECT tag_domain_id, target_id
FROM active_tag_paths
WHERE sibling
UNION ALL
SELECT s.tag_domain_id, p.target_id
FROM active_tag_paths s
         JOIN active_tag_paths p
              ON p.tag_domain_id = s.tag_domain_id AND p.source_id = s.target_id
WHERE s.sibling
  AND NOT p.sibling;
