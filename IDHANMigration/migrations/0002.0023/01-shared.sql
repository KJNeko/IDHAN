-- A changed alias consumes a visible domain input. A changed parent path
-- consumes a previously direct set input, including aliases of its child.
CREATE TYPE set_impact AS
(
    src         integer,
    dst         integer,
    from_domain boolean
);

CREATE FUNCTION refresh_set_edges(d smallint, p integer, impacts set_impact[]) RETURNS void
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    counts       display_delta[];
    parents_only boolean := NOT EXISTS (SELECT
                                        FROM unnest(impacts)
                                        WHERE from_domain);
BEGIN
    IF NOT EXISTS (SELECT
                   FROM unnest(impacts) i
                            JOIN resolved_tag_mappings m ON m.tag_domain_id = d AND m.tag_id = i.src
                   WHERE CASE WHEN i.from_domain THEN m.domain_visible ELSE m.set_direct END) THEN
        RETURN;
    END IF;

    -- Work from the final graph. Independent direct assignments, aliases and
    -- other children can all keep a destination alive after an edge is lost.
    WITH affected AS MATERIALIZED (SELECT m.record_id,
                                          i.dst                                                       AS tag_id,
                                          bool_or(i.from_domain AND coalesce(a.ideal, i.src) = i.dst) AS supplied,
                                          bool_or(parents_only AND e.src IS NOT NULL)                 AS inherited
                                   FROM unnest(impacts) i
                                            JOIN resolved_tag_mappings m ON m.tag_domain_id = d AND m.tag_id = i.src
                                            LEFT JOIN program_aliases a
                                                      ON NOT parents_only AND a.program_id = p AND a.src = i.src
                                            LEFT JOIN program_paths e
                                                      ON parents_only AND e.program_id = p AND e.kind = 'parent'
                                                          AND e.src = i.src AND e.dst = i.dst
                                   WHERE CASE WHEN i.from_domain THEN m.domain_visible ELSE m.set_direct END
                                   GROUP BY m.record_id, i.dst),
         roots AS (SELECT dst AS tag_id, dst AS root, true AS direct
                   FROM unnest(impacts)
                   WHERE NOT parents_only
                   UNION
                   SELECT i.dst, e.src, false
                   FROM unnest(impacts) i
                            JOIN program_paths e ON e.program_id = p AND e.kind = 'parent' AND e.dst = i.dst),
         suppliers AS (SELECT tag_id, root AS src, direct
                       FROM roots r
                       WHERE NOT EXISTS (SELECT FROM program_aliases a WHERE a.program_id = p AND a.src = r.root)
                       UNION ALL
                       SELECT r.tag_id, a.src, r.direct
                       FROM roots r
                                JOIN program_aliases a ON a.program_id = p AND a.ideal = r.root),
         support AS (SELECT tag_id,
                            array_agg(src) FILTER (WHERE direct)     AS inputs,
                            array_agg(src) FILTER (WHERE NOT direct) AS children
                     FROM suppliers
                     GROUP BY tag_id),
         desired AS (SELECT x.record_id,
                            x.tag_id,
                            NOT parents_only AND (x.supplied OR s.inputs IS NOT NULL AND EXISTS (SELECT
                                                                                                 FROM resolved_tag_mappings m
                                                                                                 WHERE m.tag_domain_id = d
                                                                                                   AND m.record_id = x.record_id
                                                                                                   AND m.tag_id = ANY (s.inputs)
                                                                                                   AND m.domain_visible)) AS direct,
                            x.inherited OR s.children IS NOT NULL AND EXISTS (SELECT
                                                                              FROM resolved_tag_mappings m
                                                                              WHERE m.tag_domain_id = d
                                                                                AND m.record_id = x.record_id
                                                                                AND m.tag_id = ANY (s.children)
                                                                                AND m.domain_visible)                     AS inherited
                     FROM affected x
                              LEFT JOIN support s USING (tag_id)),
         delta AS (
             MERGE INTO resolved_tag_mappings m
                 USING (SELECT *, direct OR inherited AS present FROM desired) x
                 ON m.tag_domain_id = d AND m.record_id = x.record_id AND m.tag_id = x.tag_id
                 -- A parent edit cannot change a direct assignment, even when
                 -- the final inherited path to that same tag disappears.
                 WHEN MATCHED AND parents_only AND m.set_direct THEN DO NOTHING
                 WHEN MATCHED AND NOT x.present AND NOT m.domain_candidate THEN DELETE
                 WHEN MATCHED AND (m.set_direct <> x.direct OR m.set_candidate <> x.present) THEN
                     UPDATE SET set_direct = x.direct, set_candidate = x.present, final_visible = x.present
                 WHEN NOT MATCHED AND x.present THEN
                     INSERT VALUES (x.record_id, x.tag_id, d, false, false, false, x.direct, true, true)
                     RETURNING coalesce(new.tag_id, old.tag_id) AS tag_id,
                         coalesce(new.final_visible::int, 0) - coalesce(old.final_visible::int, 0) AS n)
    SELECT array_agg((tag_id, n)::display_delta)
    INTO counts
    FROM (SELECT tag_id, sum(n) AS n FROM delta GROUP BY tag_id HAVING sum(n) <> 0) changes;
    IF counts IS NULL THEN RETURN; END IF;

    INSERT INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
    SELECT d, tag_id, 0, n
    FROM unnest(counts)
    ORDER BY tag_id
    ON CONFLICT (tag_id, tag_domain_id) DO UPDATE
        SET display_count = tag_counts.display_count + excluded.display_count;
END;
$$;
