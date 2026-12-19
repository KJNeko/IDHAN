-- Imported domains can explicitly tolerate cycles. New domains reject invalid edits.
ALTER TABLE tag_domains
    ADD COLUMN mute_tag_cycles boolean NOT NULL DEFAULT false;

CREATE TABLE effective_tag_aliases
(
    tag_domain_id smallint REFERENCES tag_domains ON DELETE CASCADE,
    source_tag_id integer NOT NULL,
    target_tag_id integer NOT NULL,
    PRIMARY KEY (tag_domain_id, source_tag_id),
    CHECK (source_tag_id <> target_tag_id)
);
CREATE INDEX ON effective_tag_aliases (tag_domain_id, target_tag_id);

CREATE FUNCTION describe_tag(k integer) RETURNS text
    LANGUAGE sql
    STABLE AS
$$
SELECT format('#%s "%s"', tag_id, tag_text)
FROM tags
WHERE tag_id = k
$$;

-- Keep source provenance through validation. A local correction takes priority
-- over an external rule on the same input. Never choose between conflicting sets.
CREATE FUNCTION compile_tag_aliases(d smallint, tolerate boolean) RETURNS void
    LANGUAGE plpgsql AS
$$
DECLARE
    conflict   integer;
    cycle_path text;
BEGIN
    CREATE TEMP TABLE merge_aliases ON COMMIT DROP AS
    SELECT source_tag_id AS src, target_tag_id AS dst, true AS local_rule
    FROM tag_domain_aliases
    WHERE tag_domain_id = d
    UNION ALL
    SELECT DISTINCT a.source_tag_id, a.target_tag_id, false
    FROM tag_relationship_set_domains s
             JOIN tag_relationship_aliases a USING (relationship_set_id)
    WHERE s.tag_domain_id = d
      AND NOT EXISTS (SELECT FROM tag_domain_aliases l WHERE l.tag_domain_id = d AND l.source_tag_id = a.source_tag_id);

    SELECT src INTO conflict FROM merge_aliases GROUP BY src HAVING count(*) > 1 LIMIT 1;
    IF FOUND THEN
        RAISE EXCEPTION 'Conflicting alias targets in domain % for %', d, describe_tag(conflict);
    END IF;
    ALTER TABLE merge_aliases
        ADD PRIMARY KEY (src);
    ANALYZE merge_aliases;

    -- Only tags whose target has another outgoing alias can participate in a loop.
    CREATE TEMP TABLE alias_loops ON COMMIT DROP AS
    WITH RECURSIVE
        links AS MATERIALIZED (SELECT a.src, a.dst
                               FROM merge_aliases a
                                        JOIN merge_aliases b ON a.dst = b.src),
        reach AS (TABLE links
                  UNION
                  SELECT r.src, l.dst
                  FROM reach r
                           JOIN links l ON r.dst = l.src)
    SELECT src
    FROM reach
    WHERE src = dst;
    IF NOT tolerate AND EXISTS (TABLE alias_loops) THEN
        WITH RECURSIVE walk(k, route, depth) AS (SELECT src, describe_tag(src), 0
                                                 FROM (SELECT min(src) src FROM alias_loops) first
                                                 UNION ALL
                                                 SELECT a.dst,
                                                        w.route || ' -[alias]-> ' || describe_tag(a.dst),
                                                        depth + 1
                                                 FROM walk w
                                                          JOIN merge_aliases a ON w.k = a.src
                                                 WHERE depth = 0
                                                    OR w.k <> (SELECT min(src) FROM alias_loops))
        SELECT route
        INTO cycle_path
        FROM walk
        ORDER BY depth DESC
        LIMIT 1;
        RAISE EXCEPTION 'Cycle detected in domain %: %', d, cycle_path;
    END IF;
    DELETE FROM merge_aliases a USING alias_loops l WHERE a.src = l.src;
    DROP TABLE alias_loops;

    -- Flatten each layer independently, then pass domain output through the sets once.
    CREATE TEMP TABLE flat_aliases ON COMMIT DROP AS
    WITH RECURSIVE
        links AS MATERIALIZED (SELECT a.src, a.dst, b.dst AS next_id
                               FROM merge_aliases a
                                        JOIN merge_aliases b
                                             ON a.dst = b.src AND a.local_rule = b.local_rule),
        paths AS (SELECT l.src, l.next_id AS dst
                  FROM links l
                  WHERE NOT EXISTS (SELECT FROM links n WHERE l.dst = n.src)
                  UNION ALL
                  SELECT l.src, p.dst
                  FROM links l
                           JOIN paths p ON l.dst = p.src)
    SELECT a.src, coalesce(p.dst, a.dst) AS dst, a.local_rule
    FROM merge_aliases a
             LEFT JOIN paths p USING (src);
    CREATE UNIQUE INDEX ON flat_aliases (src);
    ANALYZE flat_aliases;

    DELETE FROM effective_tag_aliases WHERE tag_domain_id = d;
    INSERT INTO effective_tag_aliases
    SELECT d, a.src, coalesce(s.dst, a.dst)
    FROM flat_aliases a
             LEFT JOIN flat_aliases s ON a.local_rule AND NOT s.local_rule AND s.src = a.dst;
    DROP TABLE flat_aliases, merge_aliases;
END;
$$;
