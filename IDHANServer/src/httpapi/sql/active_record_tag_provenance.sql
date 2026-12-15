-- Report only visible tags and their surviving sources.
WITH visible AS (SELECT tag_id, tag_domain_id FROM active_tag_mappings_final WHERE record_id = $1)
SELECT m.effective_tag_id, m.tag_domain_id, m.tag_id AS original_tag_id, NULL::INTEGER AS origin_id
FROM active_tag_mappings m
         JOIN visible v ON v.tag_domain_id = m.tag_domain_id AND v.tag_id = m.effective_tag_id
WHERE m.record_id = $1
UNION ALL
SELECT p.tag_id, p.tag_domain_id, NULL::INTEGER, p.origin_id
FROM active_tag_mappings_parents p
         JOIN visible v USING (tag_domain_id, tag_id)
         JOIN visible o ON o.tag_domain_id = p.tag_domain_id AND o.tag_id = p.origin_id
WHERE p.record_id = $1;
