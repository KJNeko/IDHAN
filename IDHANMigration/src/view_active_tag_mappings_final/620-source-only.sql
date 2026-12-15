CREATE VIEW active_tag_mappings_final AS
WITH siblings AS MATERIALIZED (SELECT * FROM tag_sibling_paths),
     candidates AS (SELECT record_id, tag_domain_id, effective_tag_id AS tag_id, NULL::INTEGER AS origin_id
                    FROM active_tag_mappings
                    UNION ALL
                    SELECT record_id, tag_domain_id, tag_id, origin_id
                    FROM active_tag_mappings_parents),
     records AS (SELECT record_id,
                        tag_domain_id,
                        array_agg(tag_id ORDER BY tag_id, origin_id)    AS tags,
                        array_agg(origin_id ORDER BY tag_id, origin_id) AS origins
                 FROM candidates
                 GROUP BY record_id, tag_domain_id)
SELECT r.record_id, visible.tag_id, r.tag_domain_id
FROM records r
         CROSS JOIN LATERAL (
    -- An inherited tag needs at least one visible origin. Recheck support
    -- after suppression until stable. Validation guarantees an acyclic graph.
    WITH RECURSIVE
        support AS (SELECT DISTINCT t.tag_id, t.origin_id FROM unnest(r.tags, r.origins) t(tag_id, origin_id)),
        conflicts AS (SELECT older_id, younger_id
                      FROM siblings
                      WHERE tag_domain_id = r.tag_domain_id
                        AND older_id = ANY (r.tags)
                        AND younger_id = ANY (r.tags)),
        steps(tags, previous) AS (SELECT ARRAY(SELECT DISTINCT tag_id FROM support ORDER BY tag_id), NULL::INTEGER[]
                                  UNION ALL
                                  SELECT ARRAY(
                                                 SELECT DISTINCT s.tag_id
                                                 FROM support s
                                                 WHERE (s.origin_id IS NULL OR s.origin_id = ANY (v.tags))
                                                   AND NOT EXISTS (SELECT
                                                                   FROM conflicts c
                                                                   WHERE c.younger_id = s.tag_id
                                                                     AND c.older_id = ANY (v.tags))
                                                 ORDER BY s.tag_id
                                         ),
                                         v.tags
                                  FROM steps v
                                  WHERE tags IS DISTINCT FROM previous
                                    AND EXISTS (SELECT FROM conflicts))
    SELECT unnest(tags) AS tag_id
    FROM steps
    WHERE tags = previous
       OR NOT EXISTS (SELECT FROM conflicts)
    ) visible;
