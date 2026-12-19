-- Collapse explicit aliases before inheritance. Apply only the differences so
-- duplicate support never contributes twice or churns unrelated index entries.
CREATE OR REPLACE FUNCTION refresh_resolved_records(d smallint, ids integer[]) RETURNS void
    LANGUAGE plpgsql
    SET plan_cache_mode = force_custom_plan
AS
$$
BEGIN
    PERFORM 1 FROM tag_graphs WHERE stage = 'effective' AND tag_domain_id = d FOR SHARE;
    IF NOT FOUND OR cardinality(ids) = 0 THEN
        RETURN;
    END IF;
    WITH direct AS MATERIALIZED (SELECT m.record_id, coalesce(m.ideal_id, m.tag_id) tag_id
                                 FROM active_tag_mappings m
                                 WHERE m.tag_domain_id = d
                                   AND (ids IS NULL OR m.record_id = ANY (ids))),
         candidates AS MATERIALIZED (TABLE direct
                                     UNION
                                     SELECT m.record_id, p.parent_tag_id
                                     FROM direct m
                                              JOIN effective_tag_parents p
                                                   ON p.tag_domain_id = d AND p.child_tag_id = m.tag_id),
         blocked AS MATERIALIZED (SELECT DISTINCT m.record_id, s.younger_id tag_id
                                  FROM candidates m
                                           JOIN effective_tag_siblings s
                                                ON s.tag_domain_id = d AND s.older_id = m.tag_id),
         recheck AS MATERIALIZED (SELECT DISTINCT b.record_id
                                  FROM blocked b
                                           JOIN effective_tag_parents p
                                                ON p.tag_domain_id = d AND p.child_tag_id = b.tag_id
                                           JOIN candidates c USING (record_id, tag_id)),
         desired(record_id, tag_id) AS MATERIALIZED (SELECT c.record_id, c.tag_id
                                                     FROM candidates c
                                                     WHERE NOT EXISTS (SELECT
                                                                       FROM blocked b
                                                                       WHERE b.record_id = c.record_id
                                                                         AND b.tag_id = c.tag_id)
                                                       AND NOT EXISTS (SELECT FROM recheck r WHERE r.record_id = c.record_id)
                                                     UNION ALL
                                                     SELECT r.record_id,
                                                            unnest(supported_tags(d, r.explicit_ids, c.candidate_ids))
                                                     FROM (SELECT record_id, array_agg(tag_id) explicit_ids
                                                           FROM direct
                                                                    JOIN recheck USING (record_id)
                                                           GROUP BY 1) r
                                                              JOIN (SELECT record_id, array_agg(tag_id ORDER BY tag_id) candidate_ids
                                                                    FROM candidates
                                                                             JOIN recheck USING (record_id)
                                                                    GROUP BY 1) c USING (record_id)),
         current_rows AS MATERIALIZED (SELECT record_id, tag_id
                                       FROM resolved_tag_mappings
                                       WHERE tag_domain_id = d
                                         AND (ids IS NULL OR record_id = ANY (ids))),
         removed_rows AS (
             DELETE FROM resolved_tag_mappings m
                 USING (TABLE current_rows EXCEPT TABLE desired) gone
                 WHERE m.tag_domain_id = d AND m.record_id = gone.record_id AND m.tag_id = gone.tag_id)
    INSERT
    INTO resolved_tag_mappings(record_id, tag_domain_id, tag_id)
    SELECT record_id, d, tag_id
    FROM (TABLE desired EXCEPT TABLE current_rows) added_rows;
END;
$$;

-- New mappings must see the last published revision, even when a merge was
-- already running when the originating statement began.
CREATE OR REPLACE FUNCTION resolve_mapping_changes() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    batch record;
BEGIN
    FOR batch IN SELECT tag_domain_id, array_agg(DISTINCT record_id) ids
                 FROM changed
                          JOIN tag_domains USING (tag_domain_id)
                 GROUP BY tag_domain_id
                 ORDER BY tag_domain_id
        LOOP
            PERFORM 1 FROM tag_graphs WHERE stage = 'effective' AND tag_domain_id = batch.tag_domain_id FOR SHARE;
            IF TG_OP = 'INSERT' THEN
                UPDATE active_tag_mappings m
                SET ideal_id=a.target_tag_id
                FROM changed c
                         JOIN effective_tag_aliases a
                              ON a.tag_domain_id = c.tag_domain_id AND a.source_tag_id = c.tag_id
                WHERE c.tag_domain_id = batch.tag_domain_id
                  AND m.tag_domain_id = c.tag_domain_id
                  AND m.tag_id = c.tag_id
                  AND m.record_id = c.record_id;
            END IF;
            PERFORM refresh_resolved_records(batch.tag_domain_id, batch.ids);
        END LOOP;
    RETURN NULL;
END;
$$;
