CREATE VIEW active_tag_mappings_parents AS
SELECT DISTINCT m.record_id, p.parent_id AS tag_id, p.origin_id, m.tag_domain_id
FROM active_tag_mappings m
         JOIN tag_parent_paths p
              ON p.tag_domain_id = m.tag_domain_id AND p.child_id = m.effective_tag_id;
