CREATE OR REPLACE VIEW active_tag_mappings AS
SELECT m.record_id,
       m.tag_id,
       m.tag_domain_id,
       a.target_id                     AS ideal_tag_id,
       COALESCE(a.target_id, m.tag_id) AS effective_tag_id
FROM present_tag_mappings m
         LEFT JOIN active_tag_aliases a ON a.tag_domain_id = m.tag_domain_id AND a.source_id = m.tag_id;
COMMIT;
