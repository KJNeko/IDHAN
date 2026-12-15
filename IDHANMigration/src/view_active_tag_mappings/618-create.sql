CREATE VIEW active_tag_mappings AS
SELECT m.record_id,
       m.tag_id,
       m.tag_domain_id,
       a.target_id                     AS ideal_tag_id,
       COALESCE(a.target_id, m.tag_id) AS effective_tag_id
FROM tag_mappings m
         JOIN file_info f USING (record_id)
         LEFT JOIN tag_canonical_aliases a ON a.tag_domain_id = m.tag_domain_id AND a.source_id = m.tag_id;
