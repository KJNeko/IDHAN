-- The alias compiler has already installed the new canonical IDs and paths.
-- Keep the old and new inputs together until we know which tags lost support.
CREATE FUNCTION refresh_domain_aliases(d smallint, p integer, shared integer, aliases integer[], paths parent_path[])
    RETURNS void
    LANGUAGE plpgsql
    -- One key can expand to hundreds of thousands of rows. Sorted sets
    -- avoid the badly underestimated hash aggregates on popular aliases.
    SET jit = off SET plan_cache_mode = force_custom_plan SET enable_hashagg = off AS
$$
DECLARE
    recheck    integer[];
    simple_set boolean := NOT EXISTS (SELECT
                                      FROM program_paths
                                      WHERE program_id = shared
                                        AND kind = 'parent')
        AND NOT EXISTS (SELECT
                        FROM program_aliases
                        WHERE program_id = shared);
BEGIN
    WITH changed AS (
        UPDATE active_tag_mappings m
            SET ideal_id = a.ideal
            FROM unnest(aliases) t(src)
                LEFT JOIN program_aliases a ON a.program_id = p AND a.src = t.src
            WHERE m.tag_domain_id = d AND m.tag_id = t.src AND m.ideal_id IS DISTINCT FROM a.ideal
            RETURNING m.record_id, coalesce(old.ideal_id, old.tag_id) AS before_id,
                coalesce(new.ideal_id, new.tag_id) AS after_id),
         -- Read raw assignments, not ideal_id: sibling CTEs share the pre-update
         -- snapshot. An old ideal may still be supplied explicitly or by another alias.
         previous AS (SELECT DISTINCT before_id AS tag_id FROM changed),
         suppliers AS MATERIALIZED (SELECT i.tag_id, i.tag_id AS src
                                    FROM previous i
                                    WHERE NOT EXISTS (SELECT
                                                      FROM program_aliases a
                                                      WHERE a.program_id = p AND a.src = i.tag_id)
                                    UNION ALL
                                    SELECT i.tag_id, a.src
                                    FROM previous i
                                             JOIN program_aliases a ON a.program_id = p AND a.ideal = i.tag_id),
         support AS (SELECT tag_id, array_agg(src) AS inputs FROM suppliers GROUP BY tag_id),
         lost AS MATERIALIZED (SELECT DISTINCT c.record_id, c.before_id AS tag_id
                               FROM changed c
                                        LEFT JOIN support s ON s.tag_id = c.before_id
                               WHERE NOT EXISTS (SELECT
                                                 FROM active_tag_mappings m
                                                 WHERE m.tag_domain_id = d
                                                   AND m.record_id = c.record_id
                                                   AND m.tag_id = ANY (s.inputs))),
         gained AS MATERIALIZED (SELECT DISTINCT record_id, after_id AS tag_id FROM changed),
         -- For a moved parent edge include its former direct inputs even when
         -- those records have no raw assignment to an edited alias.
         local_changes AS MATERIALIZED (SELECT *
                                        FROM lost
                                        UNION
                                        SELECT *
                                        FROM gained
                                        UNION
                                        SELECT i.record_id, e.dst
                                        FROM (TABLE lost UNION ALL TABLE gained) i
                                                 JOIN program_paths e
                                                      ON e.program_id = p AND e.kind = 'parent' AND e.src = i.tag_id
                                        UNION
                                        SELECT m.record_id, x.dst
                                        FROM unnest(paths) x
                                                 JOIN resolved_tag_mappings m
                                                      ON m.tag_domain_id = d AND m.tag_id = x.src AND m.domain_direct),
         -- A suppression-only set changes visibility, never membership.
         -- Include its destinations even when they have no local changes.
         affected AS MATERIALIZED (TABLE local_changes
                                   UNION
                                   SELECT c.record_id, e.dst
                                   FROM local_changes c
                                            JOIN program_paths e ON e.program_id = shared AND e.src = c.tag_id
                                   WHERE simple_set),
         -- A hidden child can invalidate support for every parent above it.
         -- Only affected records reaching those dependencies need full resolution.
         local_blocks AS MATERIALIZED (SELECT src, dst FROM program_paths WHERE program_id = p AND kind = 'suppresses'),
         dependent_tags AS (SELECT src
                            FROM local_blocks
                            UNION
                            SELECT dst
                            FROM local_blocks
                            UNION
                            SELECT e.dst
                            FROM local_blocks b
                                     JOIN program_paths e
                                          ON e.program_id = p AND e.kind = 'parent' AND e.src = b.dst
                            UNION
                            SELECT src
                            FROM program_paths
                            WHERE NOT simple_set
                              AND program_id = shared
                            UNION
                            SELECT dst
                            FROM program_paths
                            WHERE NOT simple_set
                              AND program_id = shared
                            UNION
                            SELECT src
                            FROM program_aliases
                            WHERE program_id = shared
                            UNION
                            SELECT ideal
                            FROM program_aliases
                            WHERE program_id = shared),
         full_refresh AS MATERIALIZED (SELECT DISTINCT record_id FROM affected WHERE tag_id IN (TABLE dependent_tags)),
         scoped AS MATERIALIZED (SELECT a.record_id,
                                        a.tag_id,
                                        m.domain_direct                                                        AS was_direct,
                                        m.final_visible                                                        AS was_visible,
                                        g.tag_id IS NOT NULL OR (m.domain_direct IS TRUE AND l.tag_id IS NULL) AS direct
                                 FROM affected a
                                          LEFT JOIN resolved_tag_mappings m
                                                    ON m.tag_domain_id = d AND m.record_id = a.record_id AND
                                                       m.tag_id = a.tag_id
                                          LEFT JOIN gained g ON g.record_id = a.record_id AND g.tag_id = a.tag_id
                                          LEFT JOIN lost l ON l.record_id = a.record_id AND l.tag_id = a.tag_id
                                 WHERE NOT EXISTS (SELECT FROM full_refresh f WHERE f.record_id = a.record_id)),
         -- A new direct input proves support immediately. For other tags
         -- stop at the first surviving child instead of enumerating every
         -- descendant of a popular parent for every affected record.
         supplied AS MATERIALIZED (SELECT DISTINCT g.record_id, e.dst AS tag_id
                                   FROM gained g
                                            JOIN program_paths e
                                                 ON e.program_id = p AND e.kind = 'parent' AND e.src = g.tag_id),
         removed_inputs AS (SELECT record_id, array_agg(tag_id ORDER BY tag_id) AS ids FROM lost GROUP BY record_id),
         membership AS MATERIALIZED (SELECT s.*,
                                            s.direct OR i.tag_id IS NOT NULL OR EXISTS (SELECT
                                                                                        FROM resolved_tag_mappings m
                                                                                                 JOIN program_paths e
                                                                                                      ON e.program_id =
                                                                                                         p AND e.kind =
                                                                                                               'parent'
                                                                                                          AND e.src =
                                                                                                              m.tag_id AND
                                                                                                         e.dst =
                                                                                                         s.tag_id
                                                                                        WHERE m.tag_domain_id = d
                                                                                          AND m.record_id = s.record_id
                                                                                          AND m.domain_direct
                                                                                          AND (r.ids IS NULL OR m.tag_id <> ALL (r.ids))) AS present
                                     FROM scoped s
                                              LEFT JOIN supplied i USING (record_id, tag_id)
                                              LEFT JOIN removed_inputs r USING (record_id)),
         -- A blocker in this batch uses its new membership. Other blockers
         -- retain the candidate flag stored before the edit.
         blocked AS (SELECT DISTINCT t.record_id, t.tag_id
                     FROM membership t
                              JOIN program_paths e ON e.program_id = shared AND e.kind = 'suppresses'
                         AND e.dst = t.tag_id
                              LEFT JOIN membership b ON b.record_id = t.record_id AND b.tag_id = e.src
                              LEFT JOIN resolved_tag_mappings m
                                        ON m.tag_domain_id = d AND m.record_id = t.record_id AND m.tag_id = e.src
                     WHERE simple_set
                       AND t.present
                       AND coalesce(b.present, m.set_candidate)),
         delta AS MATERIALIZED (SELECT t.*, b.tag_id IS NULL AS visible
                                FROM membership t
                                         LEFT JOIN blocked b USING (record_id, tag_id)),
         gone AS (
             DELETE FROM resolved_tag_mappings m USING delta x
                 WHERE NOT x.present AND x.was_direct IS NOT NULL
                     AND m.tag_domain_id = d AND m.record_id = x.record_id AND m.tag_id = x.tag_id
                 RETURNING m.tag_id, -m.final_visible::integer AS n),
         applied AS (
             INSERT INTO resolved_tag_mappings
                 SELECT record_id,
                        tag_id,
                        d,
                        direct,
                        true,
                        true,
                        true,
                        true,
                        visible
                 FROM delta
                 WHERE present
                   AND (was_direct IS DISTINCT FROM direct OR was_visible IS DISTINCT FROM visible)
                 ON CONFLICT (tag_domain_id, record_id, tag_id) DO UPDATE
                     SET domain_direct = excluded.domain_direct, final_visible = excluded.final_visible
                 RETURNING new.tag_id, new.final_visible::integer - coalesce(old.final_visible::integer, 0) AS n),
         counts AS (
             INSERT INTO tag_counts (tag_domain_id, tag_id, storage_count, display_count)
                 SELECT d, tag_id, 0, sum(n)
                 FROM (TABLE gone UNION ALL TABLE applied) changes
                 GROUP BY tag_id
                 HAVING sum(n) <> 0
                 ORDER BY tag_id
                 ON CONFLICT (tag_id, tag_domain_id) DO UPDATE
                     SET display_count = tag_counts.display_count + excluded.display_count)
    SELECT array_agg(record_id ORDER BY record_id)
    INTO recheck
    FROM full_refresh;

    IF recheck IS NOT NULL THEN
        PERFORM refresh_mapping_records(d, recheck, true, true);
    END IF;
END;
$$;

CREATE OR REPLACE FUNCTION edit_program(p integer, k text, keys integer[]) RETURNS void
    LANGUAGE plpgsql
    SET jit = off AS
$$
DECLARE
    aliases  integer[] := '{}';
    parents  integer[] := '{}';
    blockers integer[] := '{}';
    sources  integer[];
    targets  integer[];
    paths    parent_path[];
    item     record;
BEGIN
    IF k = 'alias' THEN
        -- A historical cycle may have been broken by deleting or moving
        -- one member. Restore the remaining chain, then validate the edit.
        WITH RECURSIVE
            restored(id) AS (SELECT unnest(keys)
                             UNION
                             SELECT m.src
                             FROM restored r
                                      JOIN muted_ptr_rules m
                                           ON m.program_id = p AND m.kind = 'alias' AND m.dst = r.id),
            retired AS (
                DELETE FROM muted_ptr_rules m USING restored r
                    WHERE m.program_id = p AND m.kind = 'alias' AND m.src = r.id RETURNING m.src)
        SELECT keys || ARRAY(SELECT src FROM retired)
        INTO keys;
        aliases := compile_aliases(p, keys);
        IF cardinality(aliases) = 0 THEN RETURN; END IF;
        parents := compile_rules(p, 'parent', NULL, aliases);
        blockers := compile_rules(p, 'suppresses', NULL, aliases);
        -- Validate the final state after both kinds have been normalized.
        PERFORM validate_program(p, parents || blockers);
    ELSIF k = 'parent' THEN
        parents := compile_rules(p, k, keys, NULL);
    ELSE
        blockers := compile_rules(p, k, keys, NULL);
    END IF;

    SELECT coalesce(array_agg(DISTINCT source_id), '{}'),
           array_agg(DISTINCT target_id),
           array_agg((source_id, target_id)::parent_path) FILTER (WHERE k = 'alias')
    INTO sources, targets, paths
    FROM (SELECT *
          FROM compile_paths(p, 'parent', parents)
          WHERE cardinality(parents) > 0
          UNION ALL
          SELECT *
          FROM compile_paths(p, 'suppresses', blockers)
          WHERE cardinality(blockers) > 0) delta;
    IF cardinality(aliases) = 0 AND cardinality(sources) = 0 THEN RETURN; END IF;

    FOR item IN SELECT tag_domain_id AS d, local_program = p AS local_stage, set_program
                FROM domain_programs
                WHERE local_program = p
                   OR set_program = p
                ORDER BY tag_domain_id
        LOOP
        -- A removed suppression may no longer appear in program_paths.
        -- Retain the original invalidation for edits that renormalize suppression edges.
            IF k = 'alias' AND item.local_stage AND cardinality(blockers) = 0 THEN
                PERFORM refresh_domain_aliases(item.d, p, item.set_program, aliases, paths);
                CONTINUE;
            END IF;
            IF k = 'suppresses' THEN
                IF refresh_leaf_suppression(item.d, p, item.local_stage, targets) THEN CONTINUE; END IF;
            END IF;
            PERFORM invalidate_program(item.d, p, item.local_stage, aliases, sources);
        END LOOP;
END;
$$;
