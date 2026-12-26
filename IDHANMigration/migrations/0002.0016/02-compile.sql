-- NULL keys means a new program. An edit supplies both old and new source
-- IDs. Only aliases with changed final destinations invalidate mappings.
CREATE FUNCTION compile_aliases(p integer, keys integer[]) RETURNS integer[]
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    owner     tag_programs;
    bad       integer;
    touched   integer[];
    changed   integer[];
    cycle_ids integer[];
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
        walk(src, dst, path) AS (SELECT id, id, ARRAY []::integer[]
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

-- Only walk a mixed dependency graph for validation. Expansion below never
-- crosses edge kinds. Construct the diagnostic path only on failure.
CREATE FUNCTION validate_program(p integer, roots integer[]) RETURNS void
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    bad      record;
    start_id integer;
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

-- Compare just the changed normalized sources against their old direct
-- edges. Recompute reachability for those sources and their old ancestors.
CREATE FUNCTION compile_paths(p integer, k text, touched integer[])
    RETURNS TABLE
            (
                source_id integer,
                target_id integer
            )
    LANGUAGE sql
    VOLATILE SET jit = off SET plan_cache_mode = force_custom_plan
AS
$$
WITH RECURSIVE
    changed AS (SELECT DISTINCT coalesce(n.src, o.src) AS src
                FROM (SELECT src, dst FROM program_edges WHERE program_id = p AND kind = k AND src = ANY (touched)) n
                         FULL JOIN (SELECT src, dst
                                    FROM program_paths
                                    WHERE program_id = p AND kind = k AND is_direct AND src = ANY (touched)) o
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

CREATE FUNCTION compile_rules(p integer, k text, keys integer[], aliases integer[])
    RETURNS integer[]
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    owner   tag_programs;
    touched integer[];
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

CREATE FUNCTION ensure_set_program(selection integer[]) RETURNS integer
    LANGUAGE plpgsql AS
$$
DECLARE
    p       integer;
    k       text;
    touched integer[];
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

-- The old domain projections already contain the canonical endpoints.
-- Reuse them during upgrade, verifying strict validation before publication.
INSERT INTO program_aliases
SELECT p.local_program, a.source_tag_id, a.target_tag_id, f.ideal_id
FROM tag_domain_aliases a
         JOIN domain_programs p USING (tag_domain_id)
         LEFT JOIN flattened_tag_aliases f USING (tag_domain_id, source_tag_id)
WHERE NOT EXISTS(SELECT
                 FROM muted_ptr_rules m
                 WHERE m.program_id = p.local_program
                   AND m.kind = 'alias'
                   AND m.src = a.source_tag_id
                   AND m.dst = a.target_tag_id);
DO
$$
    DECLARE
        r record;
    BEGIN
        SELECT program_id, src INTO r FROM program_aliases WHERE ideal IS NULL LIMIT 1;
        IF FOUND THEN
            RAISE EXCEPTION 'Cycle detected in % at %',program_label(r.program_id),describe_tag(r.src);
        END IF;
    END;
$$;

INSERT INTO program_rule_support
SELECT p.local_program,
       CASE r.kind WHEN 'parent' THEN 'parent' ELSE 'suppresses' END,
       r.src,
       r.dst,
       r.ideal_src,
       r.ideal_dst
FROM domain_rule_support r
         JOIN domain_programs p USING (tag_domain_id)
WHERE NOT EXISTS(SELECT
                 FROM muted_ptr_rules m
                 WHERE m.program_id = p.local_program
                   AND m.src = r.src
                   AND m.dst = r.dst
                   AND m.kind = CASE r.kind WHEN 'parent' THEN 'parent' ELSE 'suppresses' END);
INSERT INTO program_paths
SELECT p.local_program, CASE r.kind WHEN 'parent' THEN 'parent' ELSE 'suppresses' END, r.src, r.dst, r.is_direct
FROM expanded_domain_rules r
         JOIN domain_programs p USING (tag_domain_id);
ANALYZE program_rule_support;
ANALYZE program_aliases;
ANALYZE program_paths;

DO
$$
    DECLARE
        r record;
    BEGIN
        FOR r IN SELECT program_id, array_agg(DISTINCT ideal_src) AS roots FROM program_rule_support GROUP BY program_id
            LOOP
                PERFORM validate_program(r.program_id, r.roots);
            END LOOP;
        PERFORM ensure_set_program(ARRAY [relationship_set_id]) FROM tag_relationship_sets;
        UPDATE domain_programs d
        SET set_program=ensure_set_program(s.ids)
        FROM (SELECT tag_domain_id, array_agg(relationship_set_id ORDER BY relationship_set_id) ids
              FROM tag_relationship_set_domains
              GROUP BY tag_domain_id) s
        WHERE d.tag_domain_id = s.tag_domain_id;
    END;
$$;
