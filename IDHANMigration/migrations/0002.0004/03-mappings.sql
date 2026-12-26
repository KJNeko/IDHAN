ALTER TABLE tag_graphs
    ADD COLUMN failed_revision bigint,
    ADD COLUMN merge_error     text;

CREATE TABLE resolved_tag_mappings
(
    record_id     integer  NOT NULL,
    tag_domain_id smallint NOT NULL,
    tag_id        integer  NOT NULL
) PARTITION BY LIST (tag_domain_id);

CREATE FUNCTION create_resolved_partition(d smallint) RETURNS void
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF resolved_tag_mappings FOR VALUES IN (%s)',
                   'resolved_tag_mappings_domain_' || d, d);
END;
$$;
SELECT create_resolved_partition(tag_domain_id)
FROM tag_domains;

CREATE FUNCTION initialize_resolved_domain() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    PERFORM create_resolved_partition(NEW.tag_domain_id);
    RETURN NEW;
END;
$$;
CREATE TRIGGER initialize_resolved_domain
    AFTER INSERT
    ON tag_domains
    FOR EACH ROW
EXECUTE FUNCTION initialize_resolved_domain();

-- These derived rows come only from a locked domain graph. Reclaim them
-- as a batch rather than checking the same domain FK for every generated key.
CREATE FUNCTION clear_resolved_domain() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    DELETE FROM resolved_tag_mappings WHERE tag_domain_id = OLD.tag_domain_id;
    RETURN OLD;
END;
$$;
CREATE TRIGGER clear_resolved_domain
    AFTER DELETE
    ON tag_domains
    FOR EACH ROW
EXECUTE FUNCTION clear_resolved_domain();

-- Re-evaluate support only when a suppressed tag could itself supply a parent.
-- In an acyclic graph every pass settles at least one more dependency level.
CREATE FUNCTION supported_tags(d smallint, explicit_ids integer[], candidates integer[])
    RETURNS integer[]
    LANGUAGE plpgsql
    STABLE AS
$$
DECLARE
    visible      integer[] := candidates;
    next_visible integer[];
BEGIN
    FOR step IN 1..cardinality(candidates) + 1
        LOOP
            next_visible := ARRAY(
                    SELECT t
                    FROM unnest(candidates) AS tags(t)
                    WHERE (t = ANY (explicit_ids) OR EXISTS (SELECT
                                                             FROM effective_tag_parents
                                                             WHERE tag_domain_id = d
                                                               AND parent_tag_id = t
                                                               AND is_direct
                                                               AND child_tag_id = ANY (visible)))
                      AND NOT EXISTS (SELECT
                                      FROM effective_tag_siblings
                                      WHERE tag_domain_id = d
                                        AND younger_id = t
                                        AND older_id = ANY (visible))
                    ORDER BY t
                            );
            IF visible = next_visible THEN
                RETURN visible;
            END IF;
            visible := next_visible;
        END LOOP;
    RAISE EXCEPTION 'Cycle detected resolving tags in domain %', d;
END;
$$;

-- NULL requests a complete domain. A small batch must use the record index
-- even after many calls in a long-lived pooled connection.
CREATE FUNCTION refresh_resolved_records(d smallint, ids integer[]) RETURNS void
    LANGUAGE plpgsql
    SET plan_cache_mode = force_custom_plan
    SET enable_nestloop FROM CURRENT SET enable_mergejoin FROM CURRENT AS
$$
BEGIN
    PERFORM 1 FROM tag_graphs WHERE stage = 'effective' AND tag_domain_id = d FOR SHARE;
    IF NOT FOUND THEN
        RETURN;
    END IF;
    DELETE FROM resolved_tag_mappings WHERE tag_domain_id = d AND (ids IS NULL OR record_id = ANY (ids));

    -- Large domains have very different cardinalities. Give the planner actual
    -- statistics after expansion, especially when no sibling removes a parent.
    IF ids IS NULL AND EXISTS (SELECT FROM active_tag_mappings WHERE tag_domain_id = d OFFSET 10000)
        AND NOT EXISTS (SELECT
                        FROM effective_tag_siblings s
                                 JOIN effective_tag_parents p
                                      ON s.tag_domain_id = p.tag_domain_id AND s.younger_id = p.child_tag_id
                        WHERE s.tag_domain_id = d) THEN
        SET LOCAL enable_nestloop = off;
        SET LOCAL enable_mergejoin = off;
        CREATE TEMP TABLE bulk_direct ON COMMIT DROP AS
        SELECT m.record_id, coalesce(a.target_tag_id, m.tag_id) tag_id
        FROM active_tag_mappings m
                 LEFT JOIN effective_tag_aliases a
                           ON a.tag_domain_id = d AND a.source_tag_id = m.tag_id
        WHERE m.tag_domain_id = d;
        ANALYZE bulk_direct;

        CREATE TEMP TABLE bulk_candidates ON COMMIT DROP AS
        TABLE bulk_direct
        UNION
        SELECT m.record_id, p.parent_tag_id
        FROM bulk_direct m
                 JOIN effective_tag_parents p
                      ON p.tag_domain_id = d AND p.child_tag_id = m.tag_id;
        DROP TABLE bulk_direct;
        ANALYZE bulk_candidates;

        CREATE TEMP TABLE bulk_blocked ON COMMIT DROP AS
        SELECT DISTINCT m.record_id, s.younger_id tag_id
        FROM bulk_candidates m
                 JOIN effective_tag_siblings s
                      ON s.tag_domain_id = d AND s.older_id = m.tag_id;
        ANALYZE bulk_blocked;

        INSERT INTO resolved_tag_mappings
        SELECT c.record_id, d, c.tag_id
        FROM bulk_candidates c
                 LEFT JOIN bulk_blocked b USING (record_id, tag_id)
        WHERE b.tag_id IS NULL;
        DROP TABLE bulk_blocked,bulk_candidates;
        RETURN;
    END IF;

    INSERT INTO resolved_tag_mappings(record_id, tag_domain_id, tag_id)
    WITH direct AS MATERIALIZED (SELECT m.record_id, coalesce(a.target_tag_id, m.tag_id) tag_id
                                 FROM active_tag_mappings m
                                          LEFT JOIN effective_tag_aliases a
                                                    ON a.tag_domain_id = d AND a.source_tag_id = m.tag_id
                                 WHERE m.tag_domain_id = d
                                   AND (ids IS NULL OR m.record_id = ANY (ids))),
         candidates AS MATERIALIZED (TABLE direct
                                     UNION
                                     SELECT m.record_id, p.parent_tag_id
                                     FROM direct m
                                              JOIN effective_tag_parents p
                                                   ON p.tag_domain_id = d AND p.child_tag_id = m.tag_id),
         blocked AS MATERIALIZED (SELECT DISTINCT m.record_id, s.younger_id tag_id
                                  FROM candidates m
                                           JOIN effective_tag_siblings s
                                                ON s.tag_domain_id = d AND s.older_id = m.tag_id),
         recheck AS MATERIALIZED (SELECT DISTINCT b.record_id
                                  FROM blocked b
                                           JOIN effective_tag_parents p
                                                ON p.tag_domain_id = d AND p.child_tag_id = b.tag_id
                                           JOIN candidates c USING (record_id, tag_id))
    SELECT c.record_id, d, c.tag_id
    FROM candidates c
    WHERE NOT EXISTS (SELECT FROM blocked b WHERE b.record_id = c.record_id AND b.tag_id = c.tag_id)
      AND NOT EXISTS (SELECT FROM recheck r WHERE r.record_id = c.record_id)
    UNION ALL
    SELECT r.record_id, d, unnest(supported_tags(d, r.explicit_ids, c.candidate_ids))
    FROM (SELECT record_id, array_agg(tag_id) explicit_ids
          FROM direct
                   JOIN recheck USING (record_id)
          GROUP BY 1) r
             JOIN (SELECT record_id, array_agg(tag_id ORDER BY tag_id) candidate_ids
                   FROM candidates
                            JOIN recheck USING (record_id)
                   GROUP BY 1) c USING (record_id);
END;
$$;

CREATE VIEW active_tag_mappings_final AS
SELECT record_id, tag_id, tag_domain_id
FROM resolved_tag_mappings;

-- A reader sees either the old complete revision or the new complete revision.
CREATE FUNCTION rebuild_effective_tag_graph(domain_id integer) RETURNS void
    LANGUAGE plpgsql
    SET jit = off SET work_mem = '64MB' AS
$$
DECLARE
    g        tag_graphs;
    tolerate boolean;
BEGIN
    SELECT * INTO STRICT g FROM tag_graphs WHERE tag_domain_id = domain_id AND stage = 'effective' FOR UPDATE;
    SELECT mute_tag_cycles INTO STRICT tolerate FROM tag_domains WHERE tag_domain_id = domain_id;
    PERFORM compile_tag_aliases(g.tag_domain_id, tolerate);
    PERFORM compile_tag_rules(g.tag_domain_id, tolerate);
    PERFORM publish_tag_rules(g);
    PERFORM refresh_resolved_records(g.tag_domain_id, NULL);
    UPDATE tag_graphs SET built_revision=g.revision, failed_revision=NULL, merge_error=NULL WHERE graph_id = g.graph_id;
END;
$$;
