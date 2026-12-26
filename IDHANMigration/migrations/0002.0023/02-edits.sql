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
    shared   boolean   := EXISTS (SELECT
                                  FROM tag_programs
                                  WHERE program_id = p
                                    AND domain_id IS NULL);
    previous parent_path[];
    impacts  set_impact[];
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
        IF shared THEN
            -- Save the former terminals before compilation, including aliases
            -- upstream of a retarget or deletion. Never scan unrelated aliases.
            WITH RECURSIVE upstream(src) AS (SELECT unnest(keys)
                                             UNION
                                             SELECT a.src
                                             FROM upstream u
                                                      JOIN program_aliases a ON a.program_id = p AND a.dst = u.src)
            SELECT array_agg((u.src, coalesce(a.ideal, u.src))::parent_path)
            INTO previous
            FROM upstream u
                     LEFT JOIN program_aliases a ON a.program_id = p AND a.src = u.src;
        END IF;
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

    IF shared AND k IN ('alias', 'parent') AND cardinality(blockers) = 0 THEN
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
                   WHERE i.dst IN (SELECT src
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
