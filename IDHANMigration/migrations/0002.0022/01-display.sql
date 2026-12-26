-- Projection writers return their display changes. Mapping edits combine
-- these with storage changes before taking any tag_counts row locks.
CREATE TYPE display_delta AS
(
    tag_id integer,
    n      bigint
);

CREATE FUNCTION resolve_mapping_batch(d smallint, ids integer[], local_stage boolean, new_inputs boolean)
    RETURNS SETOF display_delta
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    programs domain_programs;
    inputs   tag_input[];
BEGIN
    SELECT * INTO programs FROM domain_programs WHERE tag_domain_id = d FOR SHARE;
    IF NOT FOUND OR coalesce(cardinality(ids), 0) = 0 THEN RETURN; END IF;
    IF local_stage THEN
        IF new_inputs THEN
            SELECT array_agg((record_id, coalesce(ideal_id, tag_id))::tag_input)
            INTO inputs
            FROM active_tag_mappings
            WHERE tag_domain_id = d
              AND record_id = ANY (ids);
        ELSE
            SELECT array_agg((record_id, tag_id)::tag_input)
            INTO inputs
            FROM resolved_tag_mappings
            WHERE tag_domain_id = d
              AND record_id = ANY (ids)
              AND domain_direct;
        END IF;
    END IF;

    RETURN QUERY
        WITH previous AS MATERIALIZED (SELECT *
                                       FROM resolved_tag_mappings
                                       WHERE tag_domain_id = d
                                         AND record_id = ANY (ids)),
             local_tags AS MATERIALIZED (SELECT *
                                         FROM resolve_program(programs.local_program, inputs)
                                         WHERE local_stage
                                         UNION ALL
                                         SELECT record_id, tag_id, domain_direct, domain_visible
                                         FROM previous
                                         WHERE NOT local_stage
                                           AND domain_candidate),
             affected AS MATERIALIZED (SELECT unnest(ids) AS record_id
                                       WHERE NOT local_stage
                                       UNION
                                       SELECT record_id
                                       FROM (SELECT record_id, tag_id FROM local_tags WHERE visible) n
                                                FULL JOIN (SELECT record_id, tag_id FROM previous WHERE domain_visible) o
                                                          USING (record_id, tag_id)
                                       WHERE local_stage
                                         AND (n.tag_id IS NULL OR o.tag_id IS NULL)),
             shared_inputs AS (SELECT t.record_id, coalesce(a.ideal, t.tag_id) tag_id
                               FROM local_tags t
                                        JOIN affected USING (record_id)
                                        LEFT JOIN program_aliases a
                                                  ON a.program_id = programs.set_program AND a.src = t.tag_id
                               WHERE t.visible
                                 AND (local_stage OR new_inputs)
                                 AND programs.set_program IS NOT NULL
                               UNION ALL
                               SELECT record_id, tag_id
                               FROM previous
                               WHERE NOT local_stage
                                 AND NOT new_inputs
                                 AND set_direct),
             shared_tags AS (SELECT *
                             FROM resolve_program(programs.set_program,
                                                  ARRAY(SELECT (record_id, tag_id)::tag_input FROM shared_inputs))
                             WHERE programs.set_program IS NOT NULL
                               AND EXISTS(TABLE affected)
                             UNION ALL
                             SELECT record_id, tag_id, set_direct, final_visible
                             FROM previous
                             WHERE programs.set_program IS NOT NULL
                               AND set_candidate
                               AND NOT EXISTS(SELECT
                                              FROM affected
                                              WHERE affected.record_id = previous.record_id)
                             UNION ALL
                             SELECT record_id, tag_id, true, true
                             FROM local_tags
                             WHERE programs.set_program IS NULL
                               AND visible),
             desired AS (SELECT record_id,
                                tag_id,
                                d                    AS tag_domain_id,
                                l.direct IS TRUE     AS domain_direct,
                                l.tag_id IS NOT NULL AS domain_candidate,
                                l.visible IS TRUE    AS domain_visible,
                                s.direct IS TRUE     AS set_direct,
                                s.tag_id IS NOT NULL AS set_candidate,
                                s.visible IS TRUE    AS final_visible
                         FROM local_tags l
                                  FULL JOIN shared_tags s USING (record_id, tag_id)),
             delta AS (SELECT *
                       FROM desired
                       EXCEPT
                       TABLE previous),
             obsolete AS (SELECT record_id, tag_id FROM previous EXCEPT SELECT record_id, tag_id FROM desired),
             gone AS (
                 DELETE FROM resolved_tag_mappings m USING obsolete o
                     WHERE m.tag_domain_id = d AND m.record_id = o.record_id AND m.tag_id = o.tag_id
                     RETURNING m.tag_id, -m.final_visible::int AS n),
             applied AS (
                 INSERT INTO resolved_tag_mappings TABLE delta
                     ON CONFLICT (tag_domain_id,record_id,tag_id) DO UPDATE SET
                         domain_direct = excluded.domain_direct,domain_candidate = excluded.domain_candidate,
                         domain_visible = excluded.domain_visible,set_direct = excluded.set_direct,
                         set_candidate = excluded.set_candidate,final_visible = excluded.final_visible
                     RETURNING new.tag_id,new.final_visible::int - coalesce(old.final_visible::int, 0) AS n)
        SELECT tag_id, sum(n)::bigint
        FROM (TABLE gone UNION ALL TABLE applied) x
        GROUP BY tag_id
        HAVING sum(n) <> 0;
END;
$$;

-- Existing rule edits that need a complete record refresh have no storage changes.
CREATE OR REPLACE FUNCTION refresh_mapping_batch(d smallint, ids integer[], local_stage boolean, new_inputs boolean)
    RETURNS void
    LANGUAGE plpgsql AS
$$
BEGIN
    INSERT INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
    SELECT d, tag_id, 0, n
    FROM resolve_mapping_batch(d, ids, local_stage, new_inputs)
    ORDER BY tag_id
    ON CONFLICT (tag_id, tag_domain_id) DO UPDATE
        SET display_count = tag_counts.display_count + excluded.display_count;
END;
$$;
