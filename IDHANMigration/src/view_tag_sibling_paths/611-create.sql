-- Resolve the chain independently of which tags happen to be on a record.
CREATE VIEW tag_sibling_paths AS
WITH RECURSIVE canonical AS (SELECT * FROM tag_canonical_aliases),
               edges AS (SELECT s.tag_domain_id,
                                COALESCE(o.target_id, s.older_id)   AS older_id,
                                COALESCE(y.target_id, s.younger_id) AS younger_id
                         FROM tag_siblings s
                                  LEFT JOIN canonical o
                                            ON o.tag_domain_id = s.tag_domain_id AND o.source_id = s.older_id
                                  LEFT JOIN canonical y
                                            ON y.tag_domain_id = s.tag_domain_id AND y.source_id = s.younger_id),
               paths AS (SELECT *
                         FROM edges
                         UNION
                         SELECT p.tag_domain_id, p.older_id, e.younger_id
                         FROM paths p
                                  JOIN edges e
                                       ON e.tag_domain_id = p.tag_domain_id AND e.older_id = p.younger_id)
SELECT *
FROM paths;
