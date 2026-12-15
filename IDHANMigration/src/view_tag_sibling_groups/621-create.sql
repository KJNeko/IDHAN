-- Group direct pairs by connectivity within each domain. Traversing both
-- directions here has no effect on the directed suppression rules.
CREATE VIEW tag_sibling_groups AS
WITH RECURSIVE
    links(tag_domain_id, tag_id, neighbor_id) AS (SELECT tag_domain_id, older_id, younger_id
                                                  FROM tag_siblings
                                                  UNION ALL
                                                  SELECT tag_domain_id, younger_id, older_id
                                                  FROM tag_siblings),
    reachable(tag_domain_id, tag_id, member_id) AS (SELECT tag_domain_id, tag_id, tag_id
                                                    FROM links
                                                    UNION
                                                    SELECT r.tag_domain_id, r.tag_id, l.neighbor_id
                                                    FROM reachable r
                                                             JOIN links l ON l.tag_domain_id = r.tag_domain_id AND l.tag_id = r.member_id)
-- Each member reaches the same set. Emit it once using its smallest ID.
SELECT tag_domain_id, tag_id AS group_id, array_agg(member_id ORDER BY member_id) AS tag_ids
FROM reachable
GROUP BY tag_domain_id, tag_id
HAVING tag_id = MIN(member_id);
