-- A parent change can add or remove a candidate that itself suppresses
-- other tags. When all suppressed tags are leaves, no blocked tag can
-- interrupt inheritance. Only the parent and its suppression targets change.
CREATE FUNCTION refresh_set_parent(d smallint, p integer, changed_children bigint[], parent bigint) RETURNS void
    LANGUAGE plpgsql
    SET jit = off
    SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    children bigint[];
    blockers bigint[];
    targets  bigint[];
    changed  bigint[];
    amount   bigint;
BEGIN
    SELECT coalesce(array_agg(src), '{}')
    INTO children
    FROM program_paths
    WHERE program_id = p
      AND kind = 'parent'
      AND dst = parent;
    -- If the last path disappeared, a surviving direct assignment keeps
    -- its existing visibility. No new parent needs a blocker lookup.
    IF cardinality(children) > 0 THEN
        SELECT array_agg(src)
        INTO blockers
        FROM program_paths
        WHERE program_id = p
          AND kind = 'suppresses'
          AND dst = parent;
    END IF;
    SELECT array_agg(dst)
    INTO targets
    FROM program_paths
    WHERE program_id = p
      AND kind = 'suppresses'
      AND src = parent;

    -- MERGE needs one row per record even when several children match.
    -- If no changed child still supplies the parent, check the other inputs.
    WITH inputs AS MATERIALIZED (SELECT record_id, bool_or(tag_id = ANY (children)) AS supplied
                                 FROM resolved_tag_mappings
                                 WHERE tag_domain_id = d
                                   AND tag_id = ANY (changed_children)
                                   AND set_direct
                                 GROUP BY record_id),
         affected AS MATERIALIZED (SELECT m.record_id,
                                          m.supplied OR EXISTS (SELECT
                                                                FROM resolved_tag_mappings a
                                                                WHERE a.tag_domain_id = d
                                                                  AND a.record_id = m.record_id
                                                                  AND a.tag_id = ANY (children)
                                                                  AND a.set_direct)              AS inherited,
                                          blockers IS NULL OR NOT EXISTS (SELECT
                                                                          FROM resolved_tag_mappings b
                                                                          WHERE b.tag_domain_id = d
                                                                            AND b.record_id = m.record_id
                                                                            AND b.tag_id = ANY (blockers)
                                                                            AND b.set_candidate) AS visible
                                   FROM inputs m),
         delta AS (
             MERGE INTO resolved_tag_mappings m USING affected a
                 ON m.tag_domain_id = d AND m.record_id = a.record_id AND m.tag_id = parent
                 WHEN MATCHED AND (m.set_direct OR m.set_candidate = a.inherited) THEN DO NOTHING
                 WHEN MATCHED AND NOT a.inherited AND NOT m.domain_candidate THEN DELETE
                 WHEN MATCHED THEN UPDATE SET set_candidate = a.inherited, final_visible = a.inherited AND a.visible
                 WHEN NOT MATCHED AND a.inherited THEN
                     INSERT VALUES (a.record_id, parent, d, false, false, false, false, true, a.visible)
                     RETURNING a.record_id, coalesce(new.final_visible::int, 0) -
                                            coalesce(old.final_visible::int, 0) AS n)
    SELECT array_agg(record_id) FILTER (WHERE targets IS NOT NULL), sum(n)
    INTO changed, amount
    FROM delta;

    IF amount <> 0 THEN
        INSERT INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
        VALUES (d, parent, 0, amount)
        ON CONFLICT (tag_id, tag_domain_id) DO UPDATE
            SET display_count = tag_counts.display_count + excluded.display_count;
    END IF;
    IF changed IS NULL THEN RETURN; END IF;

    -- program_paths contains transitive suppression, including paths
    -- through a parent which is itself hidden. Repeat the target filter on
    -- UPDATE so the planner can use the tag index on both sides of the join.
    WITH desired AS MATERIALIZED (SELECT m.record_id,
                                         m.tag_id,
                                         NOT EXISTS (SELECT
                                                     FROM program_paths s
                                                              JOIN resolved_tag_mappings b
                                                                   ON b.tag_domain_id = d AND b.record_id = m.record_id
                                                                       AND b.tag_id = s.src AND b.set_candidate
                                                     WHERE s.program_id = p
                                                       AND s.kind = 'suppresses'
                                                       AND s.dst = m.tag_id) AS visible
                                  FROM unnest(changed) a(record_id)
                                           JOIN resolved_tag_mappings m USING (record_id)
                                  WHERE m.tag_domain_id = d
                                    AND m.tag_id = ANY (targets)
                                    AND m.set_candidate),
         delta AS (
             UPDATE resolved_tag_mappings m SET final_visible = a.visible
                 FROM desired a WHERE m.tag_domain_id = d AND m.record_id = a.record_id
                     AND m.tag_id = ANY (targets) AND m.tag_id = a.tag_id
                     AND m.final_visible <> a.visible
                 RETURNING m.tag_id, CASE WHEN m.final_visible THEN 1 ELSE -1 END AS n)
    INSERT
    INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
    SELECT d, tag_id, 0, sum(n)
    FROM delta
    GROUP BY tag_id
    HAVING sum(n) <> 0
    ORDER BY tag_id
    ON CONFLICT (tag_id, tag_domain_id) DO UPDATE
        SET display_count = tag_counts.display_count + excluded.display_count;
END;
$$;

CREATE OR REPLACE FUNCTION edit_program(p integer, k text, keys bigint[]) RETURNS void
    LANGUAGE plpgsql
    SET jit TO 'off'
AS
$$
DECLARE
    aliases       bigint[] := '{}';
    parents       bigint[] := '{}';
    blockers      bigint[] := '{}';
    sources       bigint[];
    targets       bigint[];
    paths         parent_path[];
    item          record;
    shared        boolean  := EXISTS (SELECT
                                      FROM tag_programs
                                      WHERE program_id = p
                                        AND domain_id IS NULL);
    previous      parent_path[];
    impacts       set_impact[];
    single_parent boolean  := false;
BEGIN
    IF shared THEN
        SELECT array_agg((src, ideal)::parent_path) INTO previous FROM program_aliases WHERE program_id = p;
        PERFORM compile_scored_rules(p);

        -- Rejected edges can return after any edit. Derive the kind of
        -- change from the winners, independently of the triggering table.
        SELECT coalesce(array_agg(src), '{}'), array_agg((src, coalesce(o.dst, src))::parent_path)
        INTO aliases, previous
        FROM unnest(previous) o
                 FULL JOIN (SELECT src, ideal FROM program_aliases WHERE program_id = p) n USING (src)
        WHERE o.dst IS DISTINCT FROM n.ideal;

        parents := changed_set_sources(p, 'parent');
        blockers := changed_set_sources(p, 'suppresses');
        k := CASE
                 WHEN cardinality(aliases) > 0 THEN 'alias'
                 WHEN cardinality(parents) > 0 THEN 'parent'
                 ELSE 'suppresses' END;
    ELSIF k = 'alias' THEN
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
           array_agg((source_id, target_id)::parent_path) FILTER (WHERE k = 'alias' OR (shared AND k = 'parent'))
    INTO sources, targets, paths
    FROM (SELECT *
          FROM compile_paths(p, 'parent', parents)
          WHERE cardinality(parents) > 0
          UNION ALL
          SELECT *
          FROM compile_paths(p, 'suppresses', blockers)
          WHERE cardinality(blockers) > 0) delta;
    IF cardinality(aliases) = 0 AND cardinality(sources) = 0 THEN RETURN; END IF;

    -- Several changed paths can share a single destination.
    -- Check both the old and new graph. A removed parent edge may have
    -- been the final outgoing dependency of a suppressed child.
    IF shared AND k = 'parent' AND cardinality(blockers) = 0 AND cardinality(targets) = 1 THEN
        single_parent := NOT EXISTS (SELECT
                                     FROM program_paths s
                                     WHERE s.program_id = p
                                       AND s.kind = 'suppresses'
                                       AND (s.dst = ANY (sources) OR EXISTS (SELECT
                                                                             FROM program_paths e
                                                                             WHERE e.program_id = p
                                                                               AND e.kind = 'parent'
                                                                               AND e.src = s.dst)));
    END IF;

    IF shared AND NOT single_parent AND k IN ('alias', 'parent') AND cardinality(blockers) = 0 THEN
        -- Alias moves affect both terminals and their ancestors. Former paths
        -- absent from the new closure are included in the compile_paths delta.
        WITH terminals AS (SELECT src, dst
                           FROM unnest(previous)
                           WHERE src = ANY (aliases)
                           UNION
                           SELECT t.src, coalesce(a.ideal, t.src)
                           FROM unnest(aliases) t(src)
                                    LEFT JOIN program_aliases a ON a.program_id = p AND a.src = t.src),
             edges AS (SELECT src, dst, true
                       FROM terminals
                       UNION
                       SELECT t.src, e.dst, true
                       FROM terminals t
                                JOIN program_paths e ON e.program_id = p AND e.kind = 'parent' AND e.src = t.dst
                       UNION
                       SELECT src, dst, false
                       FROM unnest(paths))
        SELECT array_agg(e::set_impact)
        INTO impacts
        FROM edges e;

        -- Suppression can cut support at an intermediate child. Leave those
        -- cases to the resolver that follows surviving direct paths.
        IF EXISTS (WITH blocked AS (SELECT src, dst FROM program_paths WHERE program_id = p AND kind = 'suppresses')
                   SELECT
                   FROM unnest(impacts) i
                   WHERE i.src IN (SELECT dst FROM blocked)
                      OR i.dst IN (SELECT src
                                   FROM blocked
                                   UNION ALL
                                   SELECT dst
                                   FROM blocked
                                   UNION ALL
                                   SELECT e.dst
                                   FROM blocked b
                                            JOIN program_paths e
                                                 ON e.program_id = p AND e.kind = 'parent' AND e.src = b.dst)) THEN
            impacts := NULL;
        END IF;
    END IF;

    FOR item IN SELECT tag_domain_id AS d, local_program = p AS local_stage, set_program
                FROM domain_programs
                WHERE local_program = p
                   OR set_program = p
                ORDER BY tag_domain_id
        LOOP
            IF single_parent THEN
                PERFORM refresh_set_parent(item.d, p, sources, targets[1]);
                CONTINUE;
            END IF;
            IF impacts IS NOT NULL THEN
                PERFORM refresh_set_edges(item.d, p, impacts);
                CONTINUE;
            END IF;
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

DROP FUNCTION refresh_set_parent(smallint, integer, bigint, bigint);
