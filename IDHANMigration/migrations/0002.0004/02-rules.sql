CREATE TABLE effective_tag_parents
(
    tag_domain_id smallint REFERENCES tag_domains ON DELETE CASCADE,
    child_tag_id  integer NOT NULL,
    parent_tag_id integer NOT NULL,
    is_direct     boolean NOT NULL,
    PRIMARY KEY (tag_domain_id, child_tag_id, parent_tag_id),
    CHECK (child_tag_id <> parent_tag_id)
);
CREATE INDEX ON effective_tag_parents (tag_domain_id, parent_tag_id, child_tag_id);

CREATE TABLE effective_tag_siblings
(
    tag_domain_id smallint REFERENCES tag_domains ON DELETE CASCADE,
    older_id      integer NOT NULL,
    younger_id    integer NOT NULL,
    PRIMARY KEY (tag_domain_id, older_id, younger_id),
    CHECK (older_id <> younger_id)
);
CREATE INDEX ON effective_tag_siblings (tag_domain_id, younger_id, older_id);

CREATE FUNCTION tag_alias_path(d smallint, start_tag integer) RETURNS text
    LANGUAGE sql
    STABLE AS
$$
WITH RECURSIVE chain(id, visited, path) AS (SELECT start_tag, ARRAY [start_tag], describe_tag(start_tag)
                                            UNION ALL
                                            SELECT a.alias_id,
                                                   c.visited || a.alias_id,
                                                   c.path || ' -[alias]-> ' || describe_tag(a.alias_id)
                                            FROM chain c
                                                     JOIN tag_aliases a ON a.tag_domain_id = d AND a.aliased_id = c.id
                                            WHERE NOT a.alias_id = ANY (c.visited))
SELECT path
FROM chain
ORDER BY cardinality(visited) DESC
LIMIT 1
$$;

CREATE FUNCTION compile_tag_rules(d smallint, tolerate boolean) RETURNS void
    LANGUAGE plpgsql AS
$$
DECLARE
    bad       record;
    first_tag integer;
    route     text;
BEGIN
    CREATE TEMP TABLE normalized_rules ON COMMIT DROP AS
    SELECT kind,
           original_src,
           original_dst,
           coalesce(a.target_tag_id, original_src) src,
           coalesce(b.target_tag_id, original_dst) dst
    FROM (SELECT 'child-to-parent' AS kind, child_id original_src, parent_id original_dst
          FROM tag_parents
          WHERE tag_domain_id = d
          UNION ALL
          SELECT 'older-to-younger', older_id, younger_id
          FROM tag_siblings
          WHERE tag_domain_id = d) raw
             LEFT JOIN effective_tag_aliases a ON a.tag_domain_id = d AND a.source_tag_id = original_src
             LEFT JOIN effective_tag_aliases b ON b.tag_domain_id = d AND b.source_tag_id = original_dst;

    SELECT * INTO bad FROM normalized_rules WHERE src = dst LIMIT 1;
    IF FOUND AND NOT tolerate THEN
        RAISE EXCEPTION 'Cycle detected in domain %: % -[%]-> %, stored % (#% -> #%): [%] -> [%]',
            d, describe_tag(bad.src), bad.kind, describe_tag(bad.dst), bad.kind, bad.original_src, bad.original_dst,
            tag_alias_path(d, bad.original_src), tag_alias_path(d, bad.original_dst);
    END IF;
    CREATE TEMP TABLE direct_rules ON COMMIT DROP AS
    SELECT DISTINCT kind, src, dst FROM normalized_rules WHERE src <> dst;
    DROP TABLE normalized_rules;
    CREATE INDEX ON direct_rules (src);
    ANALYZE direct_rules;

    -- Check mixed dependency cycles too. Only edges on a closed path are muted.
    CREATE TEMP TABLE cyclic_rules ON COMMIT DROP AS
    WITH RECURSIVE reach AS (SELECT src, dst
                             FROM direct_rules
                             UNION
                             SELECT r.src, e.dst
                             FROM reach r
                                      JOIN direct_rules e ON r.dst = e.src)
    SELECT e.*
    FROM direct_rules e
             JOIN reach r ON r.src = e.dst AND r.dst = e.src;
    SELECT max(src) INTO first_tag FROM cyclic_rules;
    IF first_tag IS NOT NULL AND NOT tolerate THEN
        WITH RECURSIVE walk(k, seen, path) AS (SELECT first_tag, ARRAY [first_tag], describe_tag(first_tag)
                                               UNION ALL
                                               SELECT e.dst,
                                                      w.seen || e.dst,
                                                      w.path || ' -[' || e.kind || ']-> ' || describe_tag(e.dst)
                                               FROM walk w
                                                        JOIN cyclic_rules e ON w.k = e.src
                                               WHERE (w.k <> first_tag OR cardinality(w.seen) = 1)
                                                 AND (e.dst = first_tag OR NOT e.dst = ANY (w.seen)))
        SELECT path
        INTO route
        FROM walk
        WHERE k = first_tag
          AND cardinality(seen) > 1
        LIMIT 1;
        RAISE EXCEPTION 'Cycle detected in domain %: %', d, route;
    END IF;
    DELETE FROM direct_rules e USING cyclic_rules c WHERE e.src = c.src AND e.dst = c.dst;
    DROP TABLE cyclic_rules;

    -- Do not mix edge kinds during expansion. Multiple paths give one result.
    CREATE TEMP TABLE expanded_rules ON COMMIT DROP AS
    WITH RECURSIVE paths AS (TABLE direct_rules
                             UNION
                             SELECT p.kind, p.src, e.dst
                             FROM paths p
                                      JOIN direct_rules e ON e.src = p.dst AND e.kind = p.kind) TABLE paths;

    DELETE FROM effective_tag_parents WHERE tag_domain_id = d;
    DELETE FROM effective_tag_siblings WHERE tag_domain_id = d;
    INSERT INTO effective_tag_parents
    SELECT d, p.src, p.dst, e.src IS NOT NULL
    FROM expanded_rules p
             LEFT JOIN direct_rules e USING (kind, src, dst)
    WHERE p.kind = 'child-to-parent';
    INSERT INTO effective_tag_siblings
    SELECT d, src, dst
    FROM expanded_rules
    WHERE kind = 'older-to-younger';
    DROP TABLE direct_rules, expanded_rules;
END;
$$;

-- Publish all three edge kinds in one MVCC transaction. Only the effective
-- graph changes. Raw domain and set graphs remain independently inspectable.
CREATE FUNCTION publish_tag_rules(g tag_graphs) RETURNS void
    LANGUAGE plpgsql AS
$$
DECLARE
    source tag_graph_sources;
BEGIN
    IF g.stage <> 'effective' THEN
        RAISE EXCEPTION 'Expected an effective tag graph';
    END IF;
    EXECUTE format('DELETE FROM %I._ag_label_edge', g.graph_name);
    EXECUTE format('DELETE FROM %I."Tag"', g.graph_name);
    FOR source IN SELECT * FROM tag_graph_sources WHERE stage = 'domain'
        LOOP
            EXECUTE tag_graph_edge_sql(g.graph_name, source,
                                       replace(source.source_table, 'tag_domain_', 'effective_tag_'))
                USING g.tag_domain_id, ag_catalog._label_id(g.graph_name, 'Tag')::integer;
        END LOOP;
END;
$$;
