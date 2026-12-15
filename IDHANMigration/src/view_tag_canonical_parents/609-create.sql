CREATE VIEW tag_canonical_parents AS
WITH canonical AS (SELECT * FROM tag_canonical_aliases)
SELECT DISTINCT p.tag_domain_id,
                COALESCE(c.target_id, p.child_id)  AS child_id,
                COALESCE(a.target_id, p.parent_id) AS parent_id
FROM tag_parents p
         LEFT JOIN canonical c ON c.tag_domain_id = p.tag_domain_id AND c.source_id = p.child_id
         LEFT JOIN canonical a ON a.tag_domain_id = p.tag_domain_id AND a.source_id = p.parent_id;
