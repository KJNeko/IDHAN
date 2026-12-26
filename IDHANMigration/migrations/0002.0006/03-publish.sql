-- A source may have lost its alias, including through a changed intermediate.
-- Keep the update indexed on the original identity. Count only visible changes.
CREATE FUNCTION apply_ideal_changes(d smallint, sources integer[], roots integer[] DEFAULT '{}')
    RETURNS void
    LANGUAGE plpgsql
    SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    ids integer[];
BEGIN
    IF cardinality(sources) = 0 AND cardinality(roots) = 0 THEN
        RETURN;
    END IF;
    WITH targets AS (SELECT src, a.target_tag_id
                     FROM unnest(sources) src
                              LEFT JOIN effective_tag_aliases a ON a.tag_domain_id = d AND a.source_tag_id = src),
         changed AS (
             UPDATE active_tag_mappings m SET ideal_id = t.target_tag_id
                 FROM targets t WHERE m.tag_domain_id = d AND m.tag_id = t.src
                     AND m.ideal_id IS DISTINCT FROM t.target_tag_id
                 RETURNING m.record_id)
    SELECT array_agg(record_id ORDER BY record_id)
    INTO ids
    FROM (TABLE changed
          UNION
          SELECT record_id
          FROM active_tag_mappings
          WHERE tag_domain_id = d
            AND ideal_id IS NULL
            AND tag_id = ANY (roots)
          UNION
          SELECT record_id
          FROM active_tag_mappings
          WHERE tag_domain_id = d
            AND ideal_id = ANY (roots)) affected;
    -- Bound the size of each record lookup, even for a very popular tag.
    IF ids IS NOT NULL THEN
        FOR i IN 1..cardinality(ids) BY 1000
            LOOP
                PERFORM refresh_resolved_records(d, ids[i:i + 999]);
            END LOOP;
    END IF;
END;
$$;

-- Set changes, cycles and complex merges still compile the entire graph.
-- Derive affected record IDs from differences in the compiled rules, including
-- children which could supply a changed parent or suppressor in either revision.
CREATE OR REPLACE FUNCTION rebuild_effective_tag_graph(domain_id integer) RETURNS void
    LANGUAGE plpgsql
    SET jit = off SET work_mem = '64MB' AS
$$
DECLARE
    g        tag_graphs;
    d        smallint := domain_id;
    tolerate boolean;
    sources  integer[];
    roots    integer[];
BEGIN
    SELECT * INTO STRICT g FROM tag_graphs WHERE tag_domain_id = d AND stage = 'effective' FOR UPDATE;
    SELECT mute_tag_cycles INTO STRICT tolerate FROM tag_domains WHERE tag_domain_id = d;
    CREATE TEMP TABLE old_aliases ON COMMIT DROP AS
    SELECT source_tag_id, target_tag_id FROM effective_tag_aliases WHERE tag_domain_id = d;
    CREATE TEMP TABLE old_rules ON COMMIT DROP AS
    SELECT child_tag_id src, parent_tag_id dst, is_direct
    FROM effective_tag_parents
    WHERE tag_domain_id = d
    UNION ALL
    SELECT older_id, younger_id, NULL
    FROM effective_tag_siblings
    WHERE tag_domain_id = d;

    PERFORM compile_tag_aliases(d, tolerate);
    PERFORM compile_tag_rules(d, tolerate);
    SELECT ARRAY(
                   SELECT source_tag_id
                   FROM old_aliases o
                            FULL JOIN
                            (SELECT * FROM effective_tag_aliases WHERE tag_domain_id = d) n USING (source_tag_id)
                   WHERE o.target_tag_id IS DISTINCT FROM n.target_tag_id
           )
    INTO sources;
    WITH new_rules AS (SELECT child_tag_id src, parent_tag_id dst, is_direct
                       FROM effective_tag_parents
                       WHERE tag_domain_id = d
                       UNION ALL
                       SELECT older_id, younger_id, NULL
                       FROM effective_tag_siblings
                       WHERE tag_domain_id = d),
         delta AS ((TABLE old_rules EXCEPT TABLE new_rules) UNION ALL (TABLE new_rules EXCEPT TABLE old_rules)),
         changed AS (SELECT DISTINCT src FROM delta)
    SELECT ARRAY(
                   TABLE changed
                   UNION
                   SELECT src
                   FROM old_rules
                   WHERE is_direct IS NOT NULL
                     AND dst IN (TABLE changed)
                   UNION
                   SELECT src
                   FROM new_rules
                   WHERE is_direct IS NOT NULL
                     AND dst IN (TABLE changed)
           )
    INTO roots;
    DROP TABLE old_rules,old_aliases;
    PERFORM publish_tag_rules(g);
    PERFORM apply_ideal_changes(d, sources, roots);
    UPDATE tag_graphs SET built_revision=g.revision, failed_revision=NULL, merge_error=NULL WHERE graph_id = g.graph_id;
END;
$$;
