-- Suppression is transitive even across absent tags. Parent support,
-- however, must come through a surviving direct child at each level.
CREATE FUNCTION supported_program_tags(p integer, direct integer[], candidates integer[])
    RETURNS integer[]
    LANGUAGE plpgsql
    STABLE AS
$$
DECLARE
    current_ids integer[] := candidates;
    next_ids    integer[];
BEGIN
    FOR i IN 1..cardinality(candidates) + 1
        LOOP
            next_ids := ARRAY(
                    SELECT t
                    FROM unnest(candidates) x(t)
                    WHERE (t = ANY (direct) OR EXISTS(SELECT
                                                      FROM program_paths
                                                      WHERE program_id = p
                                                        AND kind = 'parent'
                                                        AND dst = t
                                                        AND is_direct
                                                        AND src = ANY (current_ids)))
                      AND NOT EXISTS(SELECT
                                     FROM program_paths
                                     WHERE program_id = p
                                       AND kind = 'suppresses'
                                       AND dst = t
                                       AND src = ANY (current_ids))
                    ORDER BY t
                        );
            IF next_ids = current_ids THEN RETURN current_ids; END IF;
            current_ids := next_ids;
        END LOOP;
    RAISE EXCEPTION 'Cycle detected in %',program_label(p);
END;
$$;

CREATE TYPE tag_input AS
(
    record_id integer,
    tag_id    integer
);

-- Both stages share the same batch evaluator. Only a suppressed tag with
-- outgoing parent edges needs the more expensive per-record support check.
CREATE FUNCTION resolve_program(p integer, inputs tag_input[])
    RETURNS TABLE
            (
                record_id integer,
                tag_id    integer,
                direct    boolean,
                visible   boolean
            )
    LANGUAGE sql
    STABLE SET jit = off SET plan_cache_mode = force_custom_plan
AS
$$
WITH given AS MATERIALIZED (SELECT DISTINCT * FROM unnest(inputs)),
     candidates AS MATERIALIZED (SELECT g.record_id, g.tag_id, true AS direct
                                 FROM given g
                                 UNION ALL
                                 SELECT DISTINCT g.record_id, e.dst, false
                                 FROM given g
                                          JOIN program_paths e
                                               ON e.program_id = p AND e.kind = 'parent' AND e.src = g.tag_id
                                 WHERE NOT EXISTS (SELECT
                                                   FROM given a
                                                   WHERE a.record_id = g.record_id
                                                     AND a.tag_id = e.dst)),
     blocked AS MATERIALIZED (SELECT DISTINCT c.record_id, s.dst tag_id
                              FROM candidates c
                                       JOIN program_paths s
                                            ON s.program_id = p AND s.kind = 'suppresses' AND s.src = c.tag_id),
     recheck AS (SELECT DISTINCT b.record_id
                 FROM blocked b
                          JOIN candidates USING (record_id, tag_id)
                          JOIN program_paths e ON e.program_id = p AND e.kind = 'parent' AND e.src = b.tag_id),
     checked AS MATERIALIZED (SELECT c.record_id,
                                     supported_program_tags(p, array_agg(c.tag_id) FILTER (WHERE c.direct),
                                                            array_agg(c.tag_id ORDER BY c.tag_id)) ids
                              FROM candidates c
                                       JOIN recheck USING (record_id)
                              GROUP BY c.record_id)
SELECT c.record_id, c.tag_id, c.direct, coalesce(c.tag_id = ANY (v.ids), b.tag_id IS NULL)
FROM candidates c
         LEFT JOIN checked v USING (record_id)
         LEFT JOIN blocked b USING (record_id, tag_id)
$$;

-- "local" resolves the domain first. A parent or suppression change can
-- reuse the existing direct inputs, without evaluating aliases again.
CREATE FUNCTION refresh_mapping_batch(d smallint, ids integer[], local_stage boolean, new_inputs boolean)
    RETURNS void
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
    INSERT
    INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
    SELECT d, tag_id, 0, sum(n)
    FROM (TABLE gone UNION ALL TABLE applied) x
    GROUP BY tag_id
    HAVING sum(n) <> 0
    ORDER BY tag_id
    ON CONFLICT(tag_id,tag_domain_id) DO UPDATE SET display_count=tag_counts.display_count + excluded.display_count;
END;
$$;

CREATE FUNCTION refresh_mapping_records(d smallint, ids integer[], local_stage boolean, new_inputs boolean)
    RETURNS void
    LANGUAGE plpgsql AS
$$
BEGIN
    FOR i IN 1..coalesce(cardinality(ids), 0) BY 1000
        LOOP
            PERFORM refresh_mapping_batch(d, ids[i:i + 999], local_stage, new_inputs);
        END LOOP;
END;
$$;

-- The old count trigger removes zeroes on storage deletes. Also remove
-- zeroes when a display change removes the final support.
CREATE FUNCTION prune_display_counts() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    DELETE
    FROM tag_counts c USING changed t
    WHERE c.tag_id = t.tag_id
      AND c.tag_domain_id = t.tag_domain_id
      AND t.display_count = 0
      AND t.storage_count = 0
      AND c.display_count = 0
      AND c.storage_count = 0;
    RETURN NULL;
END;
$$;
CREATE TRIGGER prune_display_counts
    AFTER UPDATE
    ON tag_counts
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION prune_display_counts();
