-- The old closure still holds the previous direct edges. Limit closure
-- maintenance to sources whose outgoing edges actually changed.
CREATE FUNCTION changed_set_sources(p integer, k text) RETURNS bigint[]
    LANGUAGE sql
    STABLE AS
$$
SELECT ARRAY(SELECT DISTINCT src
             FROM (SELECT src, dst FROM program_edges WHERE program_id = p AND kind = k) n
                      FULL JOIN (SELECT src, dst
                                 FROM program_paths
                                 WHERE program_id = p
                                   AND kind = k
                                   AND is_direct) o USING (src, dst)
             WHERE n.src IS NULL
                OR o.src IS NULL)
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

    -- Check both the old and new graph. A removed parent edge may have
    -- been the final outgoing dependency of a suppressed child.
    IF shared AND k = 'parent' AND cardinality(blockers) = 0 AND cardinality(paths) = 1 THEN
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
                PERFORM refresh_set_parent(item.d, p, (paths[1]).src, (paths[1]).dst);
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

CREATE OR REPLACE FUNCTION ensure_set_program(selection integer[]) RETURNS integer
    LANGUAGE plpgsql
AS
$$
DECLARE
    p integer;
BEGIN
    IF coalesce(cardinality(selection), 0) = 0 THEN RETURN NULL; END IF;
    selection := ARRAY(SELECT DISTINCT unnest(selection) ORDER BY 1);
    SELECT program_id INTO p FROM tag_programs WHERE set_ids = selection;
    IF FOUND THEN RETURN p; END IF;
    INSERT INTO tag_programs(set_ids) VALUES (selection) RETURNING program_id INTO p;
    PERFORM edit_program(p, NULL, NULL);
    RETURN p;
END;
$$;

CREATE FUNCTION sync_set_scores() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    owners integer[];
    p      integer;
BEGIN
    SELECT array_agg(relationship_set_id)
    INTO owners
    FROM added a
             JOIN removed r USING (relationship_set_id)
    WHERE a.score <> r.score;
    IF owners IS NULL THEN RETURN NULL; END IF;

    PERFORM 1
    FROM domain_programs
    WHERE set_program IN (SELECT program_id FROM tag_programs WHERE set_ids && owners)
    ORDER BY tag_domain_id FOR UPDATE;
    FOR p IN SELECT program_id FROM tag_programs WHERE set_ids && owners ORDER BY program_id
        LOOP
            PERFORM edit_program(p, NULL, NULL);
        END LOOP;
    RETURN NULL;
END;
$$;

CREATE TRIGGER lock_set_score
    BEFORE UPDATE OF score
    ON tag_relationship_sets
    FOR EACH STATEMENT
EXECUTE FUNCTION lock_set_edit();
CREATE TRIGGER sync_set_scores
    AFTER UPDATE
    ON tag_relationship_sets
    REFERENCING OLD TABLE AS removed NEW TABLE AS added
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_set_scores();
