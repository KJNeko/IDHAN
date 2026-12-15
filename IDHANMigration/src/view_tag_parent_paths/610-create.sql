-- Traverse tag pairs once per query, independently of the number of records.
CREATE VIEW tag_parent_paths AS
WITH RECURSIVE edges AS (SELECT * FROM tag_canonical_parents),
               paths(tag_domain_id, child_id, origin_id, parent_id)
                   AS (SELECT tag_domain_id, child_id, child_id, parent_id
                       FROM edges
                       UNION
                       SELECT p.tag_domain_id, p.child_id, a.child_id, a.parent_id
                       FROM paths p
                                JOIN edges a
                                     ON a.tag_domain_id = p.tag_domain_id AND a.child_id = p.parent_id)
SELECT *
FROM paths;
