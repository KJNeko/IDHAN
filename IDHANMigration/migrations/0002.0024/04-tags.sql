CREATE FUNCTION compile_aliases(p integer, keys bigint[]) RETURNS bigint[]
    LANGUAGE plpgsql
    SET jit TO 'off'
    SET plan_cache_mode TO 'force_custom_plan'
    SET recursive_worktable_factor TO '1'
AS
$$
DECLARE
    owner     tag_programs;
    bad       bigint;
    touched   bigint[];
    changed   bigint[];
    cycle_ids bigint[];
    route     text;
BEGIN
    SELECT * INTO STRICT owner FROM tag_programs WHERE program_id = p;
    IF owner.domain_id IS NULL THEN
        SELECT source_tag_id
        INTO bad
        FROM tag_relationship_aliases
        WHERE relationship_set_id = ANY (owner.set_ids)
          AND (keys IS NULL OR source_tag_id = ANY (keys))
        GROUP BY source_tag_id
        HAVING min(target_tag_id) <> max(target_tag_id)
        LIMIT 1;
        IF FOUND THEN
            RAISE EXCEPTION 'Conflicting alias targets in % for %: %', program_label(p),describe_tag(bad),
                (SELECT string_agg(DISTINCT describe_tag(target_tag_id), ', ')
                 FROM tag_relationship_aliases
                 WHERE source_tag_id = bad
                   AND relationship_set_id = ANY (owner.set_ids));
        END IF;
    END IF;

    -- Restrict both sides of the merge. WHEN NOT MATCHED BY SOURCE
    -- would require reading all unrelated target rows on a one-tag edit.
    WITH wanted AS MATERIALIZED (SELECT DISTINCT r.src, r.dst
                                 FROM tag_rule_sources r
                                 WHERE r.kind = 'alias'
                                   AND (keys IS NULL OR r.src = ANY (keys))
                                   AND (r.tag_domain_id = owner.domain_id OR r.set_id = ANY (owner.set_ids))
                                   AND NOT EXISTS (SELECT
                                                   FROM muted_ptr_rules x
                                                   WHERE x.program_id = p
                                                     AND x.kind = r.kind
                                                     AND x.src = r.src
                                                     AND x.dst = r.dst)),
         delta AS (
             MERGE INTO program_aliases a USING (TABLE wanted
                                                 UNION ALL
                                                 SELECT x.src, NULL
                                                 FROM program_aliases x
                                                 WHERE x.program_id = p
                                                   AND x.src = ANY (keys)
                                                   AND NOT EXISTS(SELECT FROM wanted w WHERE w.src = x.src)) s ON a.program_id = p AND a.src = s.src
                 WHEN MATCHED AND s.dst IS NULL THEN DELETE
                 WHEN MATCHED AND a.dst <> s.dst THEN UPDATE SET dst = s.dst
                 WHEN NOT MATCHED BY TARGET THEN INSERT VALUES (p, s.src, s.dst, NULL)
                     RETURNING coalesce(old.src, new.src) AS src)
    SELECT array_agg(src)
    INTO touched
    FROM delta;
    IF touched IS NULL THEN RETURN '{}'; END IF;

    -- The recursive path ends at a terminal tag or the first repeated tag.
    WITH RECURSIVE
        affected(id) AS (SELECT unnest(touched)
                         UNION
                         SELECT a.src
                         FROM affected f
                                  JOIN program_aliases a ON a.program_id = p AND a.dst = f.id
                         WHERE keys IS NOT NULL),
        walk(src, dst, path) AS (SELECT id, id, ARRAY []::bigint[]
                                 FROM affected
                                 UNION ALL
                                 SELECT w.src, a.dst, w.path || w.dst
                                 FROM walk w
                                          JOIN program_aliases a ON a.program_id = p AND a.src = w.dst
                                 WHERE NOT w.dst = ANY (w.path)),
        terminal AS MATERIALIZED (SELECT w.src, w.dst, w.path
                                  FROM walk w
                                  WHERE w.dst = ANY (w.path)
                                     OR NOT EXISTS(SELECT FROM program_aliases a WHERE a.program_id = p AND a.src = w.dst)),
        applied AS (
            UPDATE program_aliases a SET ideal = t.dst FROM terminal t
                WHERE a.program_id = p AND a.src = t.src AND a.ideal IS DISTINCT FROM t.dst AND NOT t.dst = ANY (t.path)
                RETURNING a.src)
    SELECT (SELECT path[array_position(path, dst):] || dst FROM terminal WHERE dst = ANY (path) LIMIT 1),
           ARRAY(SELECT src FROM applied UNION ALL SELECT src FROM terminal WHERE path = '{}')
    INTO cycle_ids,changed;
    IF cycle_ids IS NOT NULL THEN
        SELECT string_agg(describe_tag(id), ' -[alias]-> ' ORDER BY n)
        INTO route
        FROM unnest(cycle_ids) WITH ORDINALITY x(id, n);
        RAISE EXCEPTION 'Cycle detected in %: %',program_label(p),route;
    END IF;
    RETURN changed;
END;
$$;

CREATE FUNCTION compile_paths(p integer, k text, touched bigint[])
    RETURNS TABLE
            (
                source_id bigint,
                target_id bigint
            )
    LANGUAGE sql
    SET jit TO 'off'
    SET plan_cache_mode TO 'force_custom_plan'
AS
$$
WITH RECURSIVE
    changed AS (SELECT DISTINCT coalesce(n.src, o.src) AS src
                FROM (SELECT src, dst FROM program_edges WHERE program_id = p AND kind = k AND src = ANY (touched)) n
                         FULL JOIN (SELECT src, dst
                                    FROM program_paths
                                    WHERE program_id = p
                                      AND kind = k
                                      AND is_direct
                                      AND src = ANY (touched)) o
                                   USING (src, dst)
                WHERE n.src IS NULL
                   OR o.src IS NULL),
    roots AS (TABLE changed
              UNION
              SELECT e.src
              FROM program_paths e
                       JOIN changed c ON c.src = e.dst
              WHERE e.program_id = p
                AND e.kind = k),
    paths(src, dst) AS (SELECT e.ideal_src, e.ideal_dst
                        FROM program_rule_support e
                                 JOIN roots r ON r.src = e.ideal_src
                        WHERE e.program_id = p
                          AND e.kind = k
                        UNION
                        SELECT w.src, e.ideal_dst
                        FROM paths w
                                 JOIN program_rule_support e ON w.dst = e.ideal_src
                        WHERE e.program_id = p
                          AND e.kind = k),
    removed AS (
        DELETE FROM program_paths o USING roots r WHERE o.program_id = p AND o.kind = k AND o.src = r.src
            AND NOT EXISTS (SELECT FROM paths w WHERE w.src = o.src AND w.dst = o.dst)
            RETURNING o.src,o.dst),
    added AS (
        INSERT INTO program_paths SELECT p,
                                         k,
                                         w.src,
                                         w.dst,
                                         EXISTS(SELECT
                                                FROM program_rule_support e
                                                WHERE e.program_id = p
                                                  AND e.kind = k
                                                  AND e.ideal_src = w.src
                                                  AND e.ideal_dst = w.dst)
                                  FROM paths w
            ON CONFLICT (program_id,kind,src,dst) DO UPDATE SET is_direct = excluded.is_direct
                WHERE program_paths.is_direct <> excluded.is_direct
            RETURNING src,dst) TABLE removed
UNION ALL
TABLE added
$$;

CREATE FUNCTION compile_rules(p integer, k text, keys bigint[], aliases bigint[]) RETURNS bigint[]
    LANGUAGE plpgsql
    SET jit TO 'off'
    SET plan_cache_mode TO 'force_custom_plan'
AS
$$
DECLARE
    owner   tag_programs;
    touched bigint[];
BEGIN
    SELECT * INTO STRICT owner FROM tag_programs WHERE program_id = p;
    IF aliases IS NOT NULL THEN
        WITH updated AS (
            UPDATE program_rule_support r SET
                ideal_src = coalesce((SELECT ideal FROM program_aliases WHERE program_id = p AND src = r.src), r.src),
                ideal_dst = coalesce((SELECT ideal FROM program_aliases WHERE program_id = p AND src = r.dst), r.dst)
                WHERE r.program_id = p AND r.kind = k AND (r.src = ANY (aliases) OR r.dst = ANY (aliases))
                RETURNING old.ideal_src AS before_id,new.ideal_src AS after_id)
        SELECT ARRAY(SELECT before_id FROM updated UNION SELECT after_id FROM updated)
        INTO touched;
    ELSE
        WITH wanted AS MATERIALIZED (SELECT DISTINCT r.src,
                                                     r.dst,
                                                     coalesce(a.ideal, r.src) x,
                                                     coalesce(b.ideal, r.dst) y
                                     FROM tag_rule_sources r
                                              LEFT JOIN program_aliases a ON a.program_id = p AND a.src = r.src
                                              LEFT JOIN program_aliases b ON b.program_id = p AND b.src = r.dst
                                     WHERE r.kind = k
                                       AND (keys IS NULL OR r.src = ANY (keys))
                                       AND (r.tag_domain_id = owner.domain_id OR r.set_id = ANY (owner.set_ids))
                                       AND NOT EXISTS (SELECT
                                                       FROM muted_ptr_rules m
                                                       WHERE m.program_id = p
                                                         AND m.kind = k
                                                         AND m.src = r.src
                                                         AND m.dst = r.dst)),
             delta AS (
                 MERGE INTO program_rule_support e USING (TABLE wanted
                                                          UNION ALL
                                                          SELECT x.src, x.dst, NULL, NULL
                                                          FROM program_rule_support x
                                                          WHERE x.program_id = p
                                                            AND x.kind = k
                                                            AND x.src = ANY (keys)
                                                            AND NOT EXISTS(SELECT FROM wanted w WHERE w.src = x.src AND w.dst = x.dst)) s ON e.program_id = p AND e.kind = k AND e.src = s.src AND e.dst = s.dst
                     WHEN MATCHED AND s.x IS NULL THEN DELETE
                     WHEN NOT MATCHED BY TARGET THEN INSERT VALUES (p, k, s.src, s.dst, s.x, s.y)
                         RETURNING coalesce(old.ideal_src, new.ideal_src) AS id)
        SELECT array_agg(DISTINCT id)
        INTO touched
        FROM delta;
    END IF;
    IF coalesce(cardinality(touched), 0) = 0 THEN RETURN '{}'; END IF;
    IF aliases IS NULL THEN PERFORM validate_program(p, touched); END IF;
    RETURN touched;
END;
$$;

CREATE FUNCTION createbatchtags(namespaces text[], subtags text[])
    RETURNS TABLE
            (
                tag_id         bigint,
                namespace_text text,
                subtag_text    text
            )
    LANGUAGE plpgsql
AS
$$
    # variable_conflict use_column
BEGIN
    IF array_length(namespaces, 1) != array_length(subtags, 1) THEN
        RAISE EXCEPTION 'Arrays must have the same length. Namespaces: %, Subtags: %',
            array_length(namespaces, 1), array_length(subtags, 1);
    END IF;

    INSERT INTO tag_namespaces (namespace_text)
    SELECT DISTINCT fold_tag_text(n.name)
    FROM unnest(namespaces) AS n(name)
    WHERE NOT EXISTS (SELECT 1 FROM tag_namespaces ns WHERE ns.namespace_text = fold_tag_text(n.name))
    ORDER BY 1
    ON CONFLICT (namespace_text) DO NOTHING;

    -- Skip known keys before allocating serial IDs and acquire new keys in a consistent order.
    INSERT INTO tags (namespace_id, subtag_text)
    SELECT DISTINCT ns.namespace_id, fold_tag_text(t.subtag_text)
    FROM unnest(namespaces, subtags) AS t(namespace_text, subtag_text)
             JOIN tag_namespaces ns ON ns.namespace_text = fold_tag_text(t.namespace_text)
    WHERE NOT EXISTS (SELECT 1
                      FROM tags existing
                      WHERE existing.namespace_id = ns.namespace_id
                        AND existing.subtag_text = fold_tag_text(t.subtag_text))
    ORDER BY 1, 2
    ON CONFLICT (namespace_id, subtag_text) DO NOTHING;

    RETURN QUERY
        SELECT tags.tag_id, ns.namespace_text, tags.subtag_text
        FROM unnest(namespaces, subtags) WITH ORDINALITY AS t(namespace_text, subtag_text, ord)
                 JOIN tag_namespaces ns ON ns.namespace_text = fold_tag_text(t.namespace_text)
                 JOIN tags ON tags.namespace_id = ns.namespace_id AND tags.subtag_text = fold_tag_text(t.subtag_text)
        ORDER BY t.ord;
END;
$$;

CREATE FUNCTION describe_tag(k bigint) RETURNS text
    LANGUAGE sql
    STABLE
AS
$$
SELECT format('#%s "%s"', tag_id, tag_text)
FROM tags
WHERE tag_id = k
$$;

CREATE FUNCTION edit_program(p integer, k text, keys bigint[]) RETURNS void
    LANGUAGE plpgsql
    SET jit TO 'off'
AS
$$
DECLARE
    aliases  bigint[] := '{}';
    parents  bigint[] := '{}';
    blockers bigint[] := '{}';
    sources  bigint[];
    targets  bigint[];
    paths    parent_path[];
    item     record;
    shared   boolean  := EXISTS (SELECT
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

CREATE OR REPLACE FUNCTION ensure_set_program(selection integer[]) RETURNS integer
    LANGUAGE plpgsql
AS
$$
DECLARE
    p       integer;
    k       text;
    touched bigint[];
BEGIN
    IF coalesce(cardinality(selection), 0) = 0 THEN RETURN NULL; END IF;
    selection := ARRAY(SELECT DISTINCT unnest(selection) ORDER BY 1);
    SELECT program_id INTO p FROM tag_programs WHERE set_ids = selection;
    IF FOUND THEN RETURN p; END IF;
    INSERT INTO tag_programs(set_ids) VALUES (selection) RETURNING program_id INTO p;
    PERFORM compile_aliases(p, NULL);
    FOREACH k IN ARRAY ARRAY ['parent','suppresses']
        LOOP
            touched := compile_rules(p, k, NULL, NULL);
            PERFORM compile_paths(p, k, touched);
        END LOOP;
    RETURN p;
END;
$$;

CREATE FUNCTION flatten_domain_aliases(d smallint)
    RETURNS TABLE
            (
                source_tag_id bigint,
                ideal_id      bigint
            )
    LANGUAGE sql
    STABLE
    SET jit TO 'off'
    SET work_mem TO '64MB'
BEGIN
    ATOMIC
    WITH RECURSIVE
        edges AS NOT MATERIALIZED (SELECT a.source_tag_id AS src,
                                          a.target_tag_id AS dst
                                   FROM tag_domain_aliases a
                                   WHERE (a.tag_domain_id = flatten_domain_aliases.d)),
        links AS MATERIALIZED (SELECT e_1.src,
                                      e_1.dst,
                                      n.dst AS next_id
                               FROM (edges e_1
                                   JOIN edges n ON ((n.src = e_1.dst)))),
        reach(src, dst) AS (SELECT links.src,
                                   links.dst
                            FROM links
                            UNION
                            SELECT r_1.src,
                                   l.dst
                            FROM (reach r_1
                                JOIN links l ON ((l.src = r_1.dst)))),
        cycles AS MATERIALIZED (SELECT reach.src
                                FROM reach
                                WHERE (reach.src = reach.dst)),
        clean AS MATERIALIZED (SELECT l.src,
                                      l.dst,
                                      l.next_id
                               FROM links l
                               WHERE (NOT (EXISTS (SELECT
                                                   FROM cycles c
                                                   WHERE (c.src = l.src))))),
        resolved(src, ideal) AS (SELECT l.src,
                                        CASE
                                            WHEN (c.src IS NULL) THEN l.next_id
                                            ELSE l.dst
                                            END AS dst
                                 FROM (clean l
                                     LEFT JOIN cycles c ON ((c.src = l.dst)))
                                 WHERE (NOT (EXISTS (SELECT
                                                     FROM clean n
                                                     WHERE (n.src = l.dst))))
                                 UNION ALL
                                 SELECT l.src,
                                        r_1.ideal
                                 FROM (clean l
                                     JOIN resolved r_1 ON ((r_1.src = l.dst))))
    SELECT e.src,
           COALESCE(r.ideal, e.dst) AS "coalesce"
    FROM (edges e
        LEFT JOIN resolved r ON ((r.src = e.src)))
    WHERE (NOT (EXISTS (SELECT
                        FROM cycles c
                        WHERE (c.src = e.src))));
END;

CREATE FUNCTION invalidate_program(d smallint, p integer, local_stage boolean, aliases bigint[],
                                   sources bigint[]) RETURNS void
    LANGUAGE plpgsql
    SET jit TO 'off'
    SET plan_cache_mode TO 'force_custom_plan'
AS
$$
DECLARE
    ids bigint[];
BEGIN
    IF local_stage AND cardinality(aliases) > 0 THEN
        UPDATE active_tag_mappings m
        SET ideal_id=a.ideal
        FROM unnest(aliases) t(src)
                 LEFT JOIN program_aliases a ON a.program_id = p AND a.src = t.src
        WHERE m.tag_domain_id = d
          AND m.tag_id = t.src
          AND m.ideal_id IS DISTINCT FROM a.ideal;
    END IF;

    SELECT array_agg(record_id ORDER BY record_id)
    INTO ids
    FROM (SELECT record_id
          FROM active_tag_mappings
          WHERE local_stage
            AND tag_domain_id = d
            AND tag_id = ANY (aliases)
          UNION
          SELECT record_id
          FROM resolved_tag_mappings
          WHERE NOT local_stage
            AND tag_domain_id = d
            AND domain_visible
            AND tag_id = ANY (aliases)
          UNION
          SELECT record_id
          FROM resolved_tag_mappings
          WHERE tag_domain_id = d
            AND tag_id = ANY (sources)
            AND CASE WHEN local_stage THEN domain_candidate ELSE set_candidate END) records;
    IF ids IS NULL THEN RETURN; END IF;
    PERFORM refresh_mapping_records(d, ids, local_stage, cardinality(aliases) > 0);
END;
$$;

CREATE FUNCTION preview_tag_rules(d smallint, inputs bigint[], selected integer[], inspect boolean)
    RETURNS TABLE
            (
                kind         text,
                tag_id       bigint,
                tag_text     text,
                related_id   bigint,
                related_text text,
                set_id       integer,
                stage        text
            )
    LANGUAGE plpgsql
    SET jit TO 'off'
AS
$$
    # variable_conflict use_column
DECLARE
    local_id   integer;
    shared_id  integer;
    ephemeral  boolean;
    p          integer;
    direct     bigint[];
    candidates bigint[];
    visible    bigint[];
BEGIN
    SELECT local_program INTO local_id FROM domain_programs WHERE tag_domain_id = d;
    IF NOT FOUND OR EXISTS(SELECT unnest(inputs) EXCEPT SELECT tag_id FROM tags WHERE tag_id = ANY (inputs))
        OR EXISTS(SELECT unnest(selected) EXCEPT SELECT relationship_set_id FROM tag_relationship_sets) THEN
        RAISE EXCEPTION 'Unknown preview input';
    END IF;
    IF inspect THEN
        RETURN QUERY
            SELECT r.kind,
                   r.src,
                   a.tag_text,
                   r.dst,
                   b.tag_text,
                   r.set_id,
                   CASE WHEN r.set_id = 0 THEN 'domain' ELSE 'sets' END
            FROM (SELECT *
                  FROM tag_rule_sources
                  WHERE (tag_domain_id = d OR set_id = ANY (selected))
                    AND (src = inputs[1] OR dst = inputs[1])
                  ORDER BY kind, set_id, src, dst
                  LIMIT 501) r
                     JOIN tags a ON a.tag_id = r.src
                     JOIN tags b ON b.tag_id = r.dst
            ORDER BY r.kind, r.set_id, r.src, r.dst;
        RETURN;
    END IF;

    selected := ARRAY(SELECT DISTINCT unnest(selected) ORDER BY 1);
    SELECT NOT EXISTS(SELECT FROM tag_programs WHERE set_ids = selected) INTO ephemeral;
    shared_id := ensure_set_program(selected);
    FOREACH p IN ARRAY ARRAY [local_id,shared_id]
        LOOP
            EXIT WHEN p IS NULL;
            direct := ARRAY(SELECT DISTINCT coalesce(a.ideal, t)
                            FROM unnest(inputs) x(t)
                                     LEFT JOIN program_aliases a ON a.program_id = p AND a.src = t);
            candidates := ARRAY(SELECT unnest(direct)
                                UNION
                                SELECT dst
                                FROM program_paths
                                WHERE program_id = p
                                  AND kind = 'parent'
                                  AND src = ANY (direct)
                                ORDER BY 1);
            visible := supported_program_tags(p, direct, candidates);

            RETURN QUERY
                WITH steps AS (SELECT 'alias' AS kind, src, ideal AS dst
                               FROM program_aliases
                               WHERE program_id = p
                                 AND src = ANY (inputs)
                               UNION ALL
                               SELECT kind, src, dst
                               FROM program_paths
                               WHERE program_id = p
                                 AND ((kind = 'parent' AND is_direct AND src = ANY (candidates))
                                   OR (kind = 'suppresses' AND src = ANY (visible) AND dst = ANY (candidates)))
                               UNION ALL
                               SELECT CASE WHEN t = ANY (visible) THEN 'visible' ELSE 'removed' END, t, t
                               FROM unnest(candidates) x(t))
                SELECT s.kind,
                       s.src,
                       a.tag_text,
                       s.dst,
                       b.tag_text,
                       0,
                       CASE WHEN p = local_id THEN 'domain' ELSE 'sets' END
                FROM steps s
                         JOIN tags a ON a.tag_id = s.src
                         JOIN tags b ON b.tag_id = s.dst
                ORDER BY s.kind, a.tag_text, b.tag_text;
            inputs := visible;
        END LOOP;
    -- A direct SQL caller may commit the transaction.
    IF ephemeral THEN DELETE FROM tag_programs WHERE program_id = shared_id; END IF;
END;
$$;

CREATE FUNCTION program_alias_path(p integer, start_id bigint) RETURNS text
    LANGUAGE sql
    STABLE
AS
$$
WITH RECURSIVE walk(id, path) AS (SELECT start_id, describe_tag(start_id)
                                  UNION ALL
                                  SELECT a.dst, w.path || ' -[alias]-> ' || describe_tag(a.dst)
                                  FROM walk w
                                           JOIN program_aliases a ON a.program_id = p AND a.src = w.id)
SELECT path
FROM walk
ORDER BY length(path) DESC
LIMIT 1
$$;

CREATE FUNCTION refresh_domain_aliases(d smallint, p integer, shared integer, aliases bigint[],
                                       paths parent_path[]) RETURNS void
    LANGUAGE plpgsql
AS
$$
DECLARE
    inputs input_change[];
BEGIN
    WITH changed AS (
        UPDATE active_tag_mappings m
            SET ideal_id = a.ideal
            FROM unnest(aliases) t(src)
                LEFT JOIN program_aliases a ON a.program_id = p AND a.src = t.src
            WHERE m.tag_domain_id = d AND m.tag_id = t.src AND m.ideal_id IS DISTINCT FROM a.ideal
            RETURNING m.record_id, coalesce(old.ideal_id, old.tag_id) AS before_id,
                coalesce(new.ideal_id, new.tag_id) AS after_id)
    SELECT array_agg((record_id, before_id, after_id)::input_change)
    INTO inputs
    FROM changed;

    -- An unused alias can still redirect a parent of another active tag.
    IF inputs IS NULL AND coalesce(cardinality(paths), 0) = 0 THEN RETURN; END IF;

    INSERT INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
    SELECT d, tag_id, 0, sum(n)
    FROM resolve_input_changes(d, p, shared, inputs, paths)
    GROUP BY tag_id
    HAVING sum(n) <> 0
    ORDER BY tag_id
    ON CONFLICT (tag_id, tag_domain_id) DO UPDATE
        SET display_count = tag_counts.display_count + excluded.display_count;
END;
$$;

CREATE FUNCTION refresh_leaf_suppression(d smallint, p integer, local_stage boolean, targets bigint[]) RETURNS boolean
    LANGUAGE plpgsql
    SET jit TO 'off'
    SET plan_cache_mode TO 'force_custom_plan'
AS
$$
BEGIN
    IF EXISTS (SELECT
               FROM program_paths e
               WHERE e.program_id = p
                 AND e.kind = 'parent'
                 AND (e.src = ANY (targets) OR EXISTS (SELECT
                                                       FROM program_paths s
                                                       WHERE s.program_id = p
                                                         AND s.kind = 'suppresses'
                                                         AND s.dst = e.src))) THEN
        RETURN false;
    END IF;
    IF local_stage AND EXISTS(SELECT FROM domain_programs WHERE tag_domain_id = d AND set_program IS NOT NULL) THEN
        RETURN false;
    END IF;
    WITH blocked AS MATERIALIZED (SELECT DISTINCT m.record_id, s.dst tag_id
                                  FROM program_paths s
                                           JOIN resolved_tag_mappings m
                                                ON m.tag_domain_id = d AND m.tag_id = s.src
                                  WHERE s.program_id = p
                                    AND s.kind = 'suppresses'
                                    AND s.dst = ANY (targets)
                                    AND CASE WHEN local_stage THEN m.domain_candidate ELSE m.set_candidate END),
         delta AS (SELECT m.record_id, m.tag_id, b.tag_id IS NULL AS visible
                   FROM resolved_tag_mappings m
                            LEFT JOIN blocked b USING (record_id, tag_id)
                   WHERE m.tag_domain_id = d
                     AND m.tag_id = ANY (targets)
                     AND CASE WHEN local_stage THEN m.domain_candidate ELSE m.set_candidate END
                     AND m.final_visible <> (b.tag_id IS NULL)),
         applied AS (
             UPDATE resolved_tag_mappings m SET final_visible = t.visible,
                 domain_visible = CASE WHEN local_stage THEN t.visible ELSE m.domain_visible END,
                 set_direct = CASE WHEN local_stage THEN t.visible ELSE m.set_direct END,
                 set_candidate = CASE WHEN local_stage THEN t.visible ELSE m.set_candidate END
                 FROM delta t WHERE m.tag_domain_id = d AND m.record_id = t.record_id AND m.tag_id = t.tag_id
                 RETURNING m.tag_id,CASE WHEN m.final_visible THEN 1 ELSE -1 END AS n)
    INSERT
    INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
    SELECT d, tag_id, 0, sum(n)
    FROM applied
    GROUP BY tag_id
    HAVING sum(n) <> 0
    ORDER BY tag_id
    ON CONFLICT(tag_id,tag_domain_id) DO UPDATE SET display_count=tag_counts.display_count + excluded.display_count;
    RETURN true;
END;
$$;

CREATE FUNCTION refresh_mapping_batch(d smallint, ids bigint[], local_stage boolean, new_inputs boolean) RETURNS void
    LANGUAGE plpgsql
AS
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

CREATE FUNCTION refresh_mapping_records(d smallint, ids bigint[], local_stage boolean, new_inputs boolean) RETURNS void
    LANGUAGE plpgsql
AS
$$
BEGIN
    FOR i IN 1..coalesce(cardinality(ids), 0) BY 1000
        LOOP
            PERFORM refresh_mapping_batch(d, ids[i:i + 999], local_stage, new_inputs);
        END LOOP;
END;
$$;

CREATE FUNCTION remove_domain_parents(p integer, keys bigint[]) RETURNS void
    LANGUAGE plpgsql
    SET jit TO 'off'
    SET plan_cache_mode TO 'force_custom_plan'
AS
$$
DECLARE
    d       smallint;
    shared  integer;
    touched bigint[];
    paths   parent_path[];
    recheck bigint[];
BEGIN
    SELECT tag_domain_id, set_program
    INTO d, shared
    FROM domain_programs
    WHERE local_program = p;

    -- Local suppression can change support through intermediate tags.
    -- Shared aliases can merge multiple local inputs into one set input.
    IF NOT FOUND OR EXISTS (SELECT FROM program_paths WHERE program_id = p AND kind = 'suppresses')
        OR EXISTS (SELECT FROM program_aliases WHERE program_id = shared) THEN
        PERFORM edit_program(p, 'parent', keys);
        RETURN;
    END IF;

    touched := compile_rules(p, 'parent', keys, NULL);
    IF cardinality(touched) = 0 THEN RETURN; END IF;

    SELECT array_agg((source_id, target_id)::parent_path)
    INTO paths
    FROM compile_paths(p, 'parent', touched);

    -- Read the updated closure in a separate statement. A change to
    -- is_direct alone leaves the inherited mapping intact.
    SELECT array_agg(x)
    INTO paths
    FROM unnest(paths) x
    WHERE NOT EXISTS (SELECT
                      FROM program_paths e
                      WHERE e.program_id = p
                        AND e.kind = 'parent'
                        AND e.src = x.src
                        AND e.dst = x.dst);
    IF paths IS NULL THEN RETURN; END IF;

    -- If a lost tag participates in a shared rule, refresh that record as
    -- a whole, including any other paths removed by this statement.
    IF shared IS NOT NULL THEN
        SELECT array_agg(DISTINCT m.record_id ORDER BY m.record_id)
        INTO recheck
        FROM unnest(paths) x
                 JOIN resolved_tag_mappings m ON m.tag_domain_id = d AND m.tag_id = x.src AND m.domain_direct
        WHERE x.dst IN (SELECT src
                        FROM program_paths
                        WHERE program_id = shared
                        UNION
                        SELECT dst
                        FROM program_paths
                        WHERE program_id = shared);
    END IF;

    -- The closure already includes every descendant. Only direct inputs
    -- supply support, including through any surviving alternative path.
    WITH candidates AS MATERIALIZED (SELECT DISTINCT m.record_id, x.dst AS tag_id
                                     FROM unnest(paths) x
                                              JOIN resolved_tag_mappings m
                                                   ON m.tag_domain_id = d AND m.tag_id = x.src AND m.domain_direct
                                     WHERE NOT EXISTS (SELECT FROM unnest(recheck) r(id) WHERE r.id = m.record_id)),
         gone AS (
             DELETE FROM resolved_tag_mappings t USING candidates c
                 WHERE t.tag_domain_id = d AND t.record_id = c.record_id AND t.tag_id = c.tag_id
                     AND NOT t.domain_direct
                     AND NOT EXISTS (SELECT
                                     FROM resolved_tag_mappings a
                                              JOIN program_paths e ON e.program_id = p AND e.kind = 'parent'
                                         AND e.src = a.tag_id AND e.dst = c.tag_id
                                     WHERE a.tag_domain_id = d
                                       AND a.record_id = c.record_id
                                       AND a.domain_direct)
                 RETURNING t.tag_id, t.final_visible),
         counts AS (SELECT tag_id, count(*) AS removed FROM gone WHERE final_visible GROUP BY tag_id)
    UPDATE tag_counts c
    SET display_count = c.display_count - counts.removed
    FROM counts
    WHERE c.tag_domain_id = d
      AND c.tag_id = counts.tag_id;

    IF recheck IS NOT NULL THEN
        PERFORM refresh_mapping_records(d, recheck, true, false);
    END IF;
END;
$$;

CREATE OR REPLACE FUNCTION resolve_input_changes(d smallint, p integer, shared integer, inputs input_change[],
                                                 paths parent_path[]) RETURNS SETOF display_delta
    LANGUAGE plpgsql
    SET jit TO 'off'
    SET plan_cache_mode TO 'force_custom_plan'
    SET enable_hashagg TO 'off'
AS
$$
DECLARE
    recheck    bigint[];
    counts     display_delta[];
    simple_set boolean := NOT EXISTS (SELECT
                                      FROM program_paths
                                      WHERE program_id = shared
                                        AND kind = 'parent')
        AND NOT EXISTS (SELECT
                        FROM program_aliases
                        WHERE program_id = shared);
BEGIN
    -- The active write is complete. Check remaining support against the
    -- current raw assignments and the new alias destinations.
    WITH changed AS MATERIALIZED (SELECT * FROM unnest(inputs)),
         previous AS (SELECT DISTINCT before_id AS tag_id FROM changed WHERE before_id IS NOT NULL),
         suppliers AS MATERIALIZED (SELECT i.tag_id, i.tag_id AS src
                                    FROM previous i
                                    WHERE NOT EXISTS (SELECT
                                                      FROM program_aliases a
                                                      WHERE a.program_id = p
                                                        AND a.src = i.tag_id)
                                    UNION ALL
                                    SELECT i.tag_id, a.src
                                    FROM previous i
                                             JOIN program_aliases a ON a.program_id = p AND a.ideal = i.tag_id),
         support AS (SELECT tag_id, array_agg(src) AS inputs FROM suppliers GROUP BY tag_id),
         lost AS MATERIALIZED (SELECT DISTINCT c.record_id, c.before_id AS tag_id
                               FROM changed c
                                        LEFT JOIN support s ON s.tag_id = c.before_id
                               WHERE c.before_id IS NOT NULL
                                 AND NOT EXISTS (SELECT
                                                 FROM active_tag_mappings m
                                                 WHERE m.tag_domain_id = d
                                                   AND m.record_id = c.record_id
                                                   AND m.tag_id = ANY (s.inputs))),
         gained AS MATERIALIZED (SELECT DISTINCT record_id, after_id AS tag_id FROM changed WHERE after_id IS NOT NULL),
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
                 RETURNING new.tag_id, new.final_visible::integer - coalesce(old.final_visible::integer, 0) AS n)
    SELECT ARRAY(SELECT (tag_id, sum(n))::display_delta
                 FROM (TABLE gone UNION ALL TABLE applied) changes
                 GROUP BY tag_id
                 HAVING sum(n) <> 0),
           ARRAY(SELECT record_id FROM full_refresh ORDER BY record_id)
    INTO counts, recheck;

    RETURN QUERY SELECT * FROM unnest(counts);
    FOR i IN 1..cardinality(recheck) BY 1000
        LOOP
            RETURN QUERY SELECT * FROM resolve_mapping_batch(d, recheck[i:i + 999], true, true);
        END LOOP;
END;
$$;

CREATE FUNCTION resolve_mapping_batch(d smallint, ids bigint[], local_stage boolean, new_inputs boolean) RETURNS SETOF display_delta
    LANGUAGE plpgsql
    SET jit TO 'off'
    SET plan_cache_mode TO 'force_custom_plan'
AS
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

CREATE FUNCTION supported_program_tags(p integer, direct bigint[], candidates bigint[]) RETURNS bigint[]
    LANGUAGE plpgsql
    STABLE
AS
$$
DECLARE
    current_ids bigint[] := candidates;
    next_ids    bigint[];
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

CREATE FUNCTION resolve_program(p integer, inputs tag_input[])
    RETURNS TABLE
            (
                record_id bigint,
                tag_id    bigint,
                direct    boolean,
                visible   boolean
            )
    LANGUAGE sql
    STABLE
    SET jit TO 'off'
    SET plan_cache_mode TO 'force_custom_plan'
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
     -- Without parent paths no blocked tag can supply another tag. Test once
     -- before the join to avoid rescanning candidates for each blocked tag.
     recheck AS (SELECT DISTINCT b.record_id
                 FROM blocked b
                          JOIN candidates USING (record_id, tag_id)
                          JOIN program_paths e ON e.program_id = p AND e.kind = 'parent' AND e.src = b.tag_id
                 WHERE EXISTS (SELECT FROM program_paths WHERE program_id = p AND kind = 'parent')),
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

CREATE OR REPLACE FUNCTION select_set_program(d smallint) RETURNS void
    LANGUAGE plpgsql
    SET jit TO 'off'
AS
$$
DECLARE
    before_id integer;
    after_id  integer;
    aliases   bigint[];
    sources   bigint[];
BEGIN
    SELECT set_program INTO before_id FROM domain_programs WHERE tag_domain_id = d FOR UPDATE;
    IF NOT FOUND THEN RETURN; END IF;
    BEGIN
        after_id := ensure_set_program(ARRAY(SELECT relationship_set_id
                                             FROM tag_relationship_set_domains
                                             WHERE tag_domain_id = d
                                             ORDER BY relationship_set_id));
    EXCEPTION
        WHEN raise_exception THEN
            RAISE EXCEPTION '% while applying sets to domain %',SQLERRM,d;
    END;
    IF before_id IS NOT DISTINCT FROM after_id THEN RETURN; END IF;
    UPDATE domain_programs SET set_program=after_id WHERE tag_domain_id = d;
    aliases := ARRAY(SELECT src
                     FROM (SELECT src, ideal FROM program_aliases WHERE program_id = before_id) a
                              FULL JOIN (SELECT src, ideal FROM program_aliases WHERE program_id = after_id) b
                                        USING (src)
                     WHERE a.ideal IS DISTINCT FROM b.ideal);
    sources := ARRAY(SELECT DISTINCT src
                     FROM (SELECT * FROM program_paths WHERE program_id = before_id) a
                              FULL JOIN (SELECT * FROM program_paths WHERE program_id = after_id) b
                                        USING (kind, src, dst)
                     WHERE a.is_direct IS DISTINCT FROM b.is_direct);
    PERFORM invalidate_program(d, after_id, false, aliases, sources);
END;
$$;

CREATE OR REPLACE FUNCTION sync_active_file_mappings() RETURNS trigger
    LANGUAGE plpgsql
AS
$$
DECLARE
    ids     bigint[];
    removed active_tag_mappings[];
    added   active_tag_mappings[];
BEGIN
    IF TG_OP = 'UPDATE' THEN
        SELECT array_agg(record_id)
        INTO ids
        FROM outgoing
                 FULL JOIN incoming USING (record_id)
        WHERE outgoing.record_id IS NULL
           OR incoming.record_id IS NULL;
    ELSIF TG_OP = 'INSERT' THEN
        SELECT array_agg(record_id) INTO ids FROM incoming;
    ELSE
        SELECT array_agg(record_id) INTO ids FROM outgoing;
    END IF;
    IF ids IS NULL THEN RETURN NULL; END IF;

    PERFORM 1 FROM records WHERE record_id = ANY (ids) ORDER BY record_id FOR NO KEY UPDATE;
    PERFORM 1
    FROM domain_programs
    WHERE tag_domain_id IN (SELECT tag_domain_id FROM tag_mappings WHERE record_id = ANY (ids))
    ORDER BY tag_domain_id FOR SHARE;
    -- A joint file/mapping delete may already have removed the raw rows.
    IF NOT FOUND THEN
        IF TG_OP = 'INSERT' OR NOT EXISTS (SELECT FROM active_tag_mappings WHERE record_id = ANY (ids)) THEN
            RETURN NULL;
        END IF;
    END IF;

    IF TG_OP <> 'INSERT' THEN
        WITH deleted AS (
            DELETE FROM active_tag_mappings WHERE record_id = ANY (ids) RETURNING *)
        SELECT array_agg(x::active_tag_mappings)
        INTO removed
        FROM deleted x;
    END IF;
    IF TG_OP <> 'DELETE' THEN
        WITH inserted AS (
            INSERT INTO active_tag_mappings (record_id, tag_id, tag_domain_id, ideal_id)
                SELECT m.record_id, m.tag_id, m.tag_domain_id, a.ideal
                FROM tag_mappings m
                         JOIN incoming USING (record_id)
                         JOIN domain_programs p USING (tag_domain_id)
                         LEFT JOIN program_aliases a ON a.program_id = p.local_program AND a.src = m.tag_id
                WHERE m.record_id = ANY (ids)
                ON CONFLICT DO NOTHING RETURNING *)
        SELECT array_agg(x::active_tag_mappings)
        INTO added
        FROM inserted x;
    END IF;
    IF removed IS NOT NULL OR added IS NOT NULL THEN
        PERFORM apply_active_changes(removed, added);
    END IF;
    RETURN NULL;
END;
$$;

CREATE OR REPLACE FUNCTION sync_programs() RETURNS trigger
    LANGUAGE plpgsql
AS
$_$
DECLARE
    edits  text;
    owners integer[];
    keys   bigint[];
    d      smallint;
    p      integer;
    source tag_graph_sources;
BEGIN
    -- UPDATE contributes only edges that changed, even across multiple owners.
    IF TG_OP = 'DELETE' THEN
        IF NOT EXISTS (TABLE removed) THEN RETURN NULL; END IF;
    ELSIF NOT EXISTS (TABLE added) THEN
        RETURN NULL;
    END IF;

    edits := CASE TG_OP
                 WHEN 'INSERT' THEN 'TABLE added'
                 WHEN 'DELETE' THEN 'TABLE removed'
                 ELSE '(TABLE added EXCEPT TABLE removed) UNION ALL (TABLE removed EXCEPT TABLE added)' END;
    IF TG_TABLE_NAME = 'tag_relationship_set_domains' THEN
        FOR d IN EXECUTE format('SELECT DISTINCT tag_domain_id FROM (%s) x ORDER BY 1', edits)
            LOOP
                PERFORM select_set_program(d);
            END LOOP;
        IF NOT FOUND THEN RETURN NULL; END IF;
        DELETE
        FROM tag_programs t
        WHERE cardinality(set_ids) > 1
          AND NOT EXISTS(SELECT FROM domain_programs WHERE set_program = t.program_id);
        RETURN NULL;
    END IF;

    SELECT * INTO STRICT source FROM tag_graph_sources WHERE source_table = TG_TABLE_NAME;
    EXECUTE format('SELECT array_agg(DISTINCT %I),array_agg(DISTINCT %I) FROM (%s) x',
                   source.owner_column, source.from_column, edits) INTO owners,keys;
    IF owners IS NULL THEN RETURN NULL; END IF;
    IF source.stage = 'set' THEN
        PERFORM ensure_set_program(ARRAY [relationship_set_id])
        FROM tag_relationship_sets
        WHERE relationship_set_id = ANY (owners);
    ELSIF TG_OP <> 'INSERT' THEN
        EXECUTE format('DELETE FROM muted_ptr_rules m USING domain_programs d,(%3$s) r
            WHERE d.local_program=m.program_id AND d.tag_domain_id=r.tag_domain_id
            AND m.kind=$1 AND m.src=r.%1$I AND m.dst=r.%2$I', source.from_column, source.to_column,
                       CASE WHEN TG_OP = 'DELETE' THEN 'TABLE removed' ELSE 'TABLE removed EXCEPT TABLE added' END)
            USING lower(source.edge_label);
    END IF;
    PERFORM 1
    FROM domain_programs
    WHERE (source.stage = 'domain' AND tag_domain_id = ANY (owners))
       OR (source.stage = 'set' AND set_program IN (SELECT program_id FROM tag_programs WHERE set_ids && owners))
    ORDER BY tag_domain_id FOR UPDATE;
    FOR p IN SELECT program_id
             FROM tag_programs
             WHERE (source.stage = 'domain' AND domain_id = ANY (owners))
                OR (source.stage = 'set' AND set_ids && owners AND
                    NOT EXISTS (SELECT unnest(set_ids) EXCEPT SELECT relationship_set_id FROM tag_relationship_sets))
             ORDER BY program_id
        LOOP
            IF TG_TABLE_NAME = 'tag_domain_parents' AND TG_OP = 'DELETE' THEN
                PERFORM remove_domain_parents(p, keys);
            ELSE
                PERFORM edit_program(p, lower(source.edge_label), keys);
            END IF;
        END LOOP;
    RETURN NULL;
END;
$_$;

CREATE FUNCTION tag_provenance(r bigint)
    RETURNS TABLE
            (
                tag_id          bigint,
                tag_domain_id   smallint,
                original_tag_id bigint,
                origin_id       bigint
            )
    LANGUAGE sql
    STABLE
AS
$$
WITH tags_here AS MATERIALIZED (SELECT m.*, p.local_program, p.set_program
                                FROM resolved_tag_mappings m
                                         JOIN domain_programs p USING (tag_domain_id)
                                WHERE m.record_id = r),
     passed AS (SELECT m.*, coalesce(a.ideal, m.tag_id) AS output
                FROM tags_here m
                         LEFT JOIN program_aliases a ON a.program_id = m.set_program AND a.src = m.tag_id
                WHERE m.domain_visible),
     sources AS (SELECT t.output, t.tag_domain_id, m.tag_id, NULL::bigint
                 FROM passed t
                          JOIN active_tag_mappings m ON m.tag_domain_id = t.tag_domain_id AND m.record_id = r
                     AND coalesce(m.ideal_id, m.tag_id) = t.tag_id
                 UNION
                 SELECT t.output, t.tag_domain_id, NULL, c.tag_id
                 FROM passed t
                          JOIN program_paths e
                               ON e.program_id = t.local_program AND e.kind = 'parent' AND e.is_direct AND
                                  e.dst = t.tag_id
                          JOIN passed c ON c.tag_domain_id = t.tag_domain_id AND c.tag_id = e.src
                 UNION
                 SELECT e.dst, c.tag_domain_id, NULL, c.tag_id
                 FROM tags_here c
                          JOIN program_paths e ON e.program_id = c.set_program AND e.kind = 'parent' AND e.is_direct AND
                                                  e.src = c.tag_id
                 WHERE c.final_visible)
SELECT s.*
FROM sources s
         JOIN tags_here v ON v.tag_domain_id = s.tag_domain_id AND v.tag_id = s.output
WHERE v.final_visible
$$;

CREATE FUNCTION tag_text(tag_id_i bigint) RETURNS text
    LANGUAGE sql
    IMMUTABLE
AS
$$
SELECT tag_text(namespace_id, subtag_text)
FROM tags
WHERE tag_id = tag_id_i;
$$;

CREATE FUNCTION validate_program(p integer, roots bigint[]) RETURNS void
    LANGUAGE plpgsql
    SET jit TO 'off'
    SET plan_cache_mode TO 'force_custom_plan'
AS
$$
DECLARE
    bad      record;
    start_id bigint;
    route    text;
BEGIN
    SELECT *, CASE kind WHEN 'parent' THEN 'child-to-parent' ELSE 'older-to-younger' END label
    INTO bad
    FROM program_rule_support
    WHERE program_id = p
      AND ideal_src = ideal_dst
      AND ideal_src = ANY (roots)
    LIMIT 1;
    IF FOUND THEN
        RAISE EXCEPTION 'Cycle detected in %: % -[%]-> %, stored % (#% -> #%): [%] -> [%]',
            program_label(p),describe_tag(bad.ideal_src),bad.label,describe_tag(bad.ideal_dst),bad.label,
            bad.src,bad.dst,program_alias_path(p, bad.src),program_alias_path(p, bad.dst);
    END IF;
    WITH RECURSIVE reach(root, node) AS (SELECT ideal_src, ideal_dst
                                         FROM program_rule_support
                                         WHERE program_id = p
                                           AND ideal_src = ANY (roots)
                                         UNION
                                         SELECT r.root, e.ideal_dst
                                         FROM reach r
                                                  JOIN program_rule_support e
                                                       ON e.program_id = p AND e.ideal_src = r.node)
    SELECT max(root)
    INTO start_id
    FROM reach
    WHERE root = node;
    IF start_id IS NULL THEN RETURN; END IF;
    WITH RECURSIVE walk(id, seen, path) AS (SELECT start_id, ARRAY [start_id], describe_tag(start_id)
                                            UNION ALL
                                            SELECT e.ideal_dst,
                                                   w.seen || e.ideal_dst,
                                                   w.path ||
                                                   CASE e.kind
                                                       WHEN 'parent' THEN ' -[child-to-parent]-> '
                                                       ELSE ' -[older-to-younger]-> ' END ||
                                                   describe_tag(e.ideal_dst)
                                            FROM walk w
                                                     JOIN program_rule_support e ON e.program_id = p AND e.ideal_src = w.id
                                            WHERE (cardinality(seen) = 1 OR w.id <> start_id)
                                              AND (e.ideal_dst = start_id OR NOT e.ideal_dst = ANY (w.seen)))
    SELECT path
    INTO route
    FROM walk
    WHERE id = start_id
      AND cardinality(seen) > 1
    LIMIT 1;
    RAISE EXCEPTION 'Cycle detected in %: %',program_label(p),route;
END;
$$;
