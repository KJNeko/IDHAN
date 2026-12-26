CREATE OR REPLACE FUNCTION resolve_program(p integer, inputs tag_input[])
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

CREATE TYPE parent_path AS
(
    src integer,
    dst integer
);

-- sync_programs has locked the domain. A deletion can only remove paths
-- or turn a direct path into an indirect one.
CREATE FUNCTION remove_domain_parents(p integer, keys integer[]) RETURNS void
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    d       smallint;
    shared  integer;
    touched integer[];
    paths   parent_path[];
    recheck integer[];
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

CREATE OR REPLACE FUNCTION sync_programs() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    edits  text;
    owners integer[];
    keys   integer[];
    d      smallint;
    p      integer;
    source tag_graph_sources;
BEGIN
    edits := CASE TG_OP
                 WHEN 'INSERT' THEN 'TABLE added'
                 WHEN 'DELETE' THEN 'TABLE removed'
                 ELSE 'TABLE added UNION ALL TABLE removed' END;
    IF TG_TABLE_NAME = 'tag_relationship_set_domains' THEN
        FOR d IN EXECUTE format('SELECT DISTINCT tag_domain_id FROM (%s) x ORDER BY 1', edits)
            LOOP
                PERFORM select_set_program(d);
            END LOOP;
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
        EXECUTE format('DELETE FROM muted_ptr_rules m USING domain_programs d,removed r
            WHERE d.local_program=m.program_id AND d.tag_domain_id=r.tag_domain_id
            AND m.kind=$1 AND m.src=r.%I AND m.dst=r.%I', source.from_column, source.to_column)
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
$$;
