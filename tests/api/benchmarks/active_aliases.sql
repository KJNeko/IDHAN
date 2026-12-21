-- Run once per benchmark session after setting the IDHAN search path.
-- Keep the source relationships intact. Rebuild the snapshot after edits.
CREATE TEMP TABLE benchmark_aliases AS
WITH RECURSIVE edges AS (
    SELECT tag_domain_id, aliased_id AS src, alias_id AS dst
    FROM tag_aliases
), reach AS (
    -- UNION visits each reachable pair once, even when a path loops.
    SELECT tag_domain_id, src, dst FROM edges
    UNION
    SELECT r.tag_domain_id, r.src, e.dst
    FROM reach r
    JOIN edges e ON e.tag_domain_id = r.tag_domain_id AND e.src = r.dst
)
SELECT e.tag_domain_id, e.src AS aliased_id, e.dst AS alias_id
FROM edges e
-- Mute A -> B only if B can reach A in the same domain.
WHERE NOT EXISTS (
    SELECT 1
    FROM reach r
    WHERE r.tag_domain_id = e.tag_domain_id AND r.src = e.dst AND r.dst = e.src
);

CREATE UNIQUE INDEX ON benchmark_aliases (tag_domain_id, aliased_id, alias_id);
ANALYZE benchmark_aliases;

-- Work backwards from terminal aliases. A -> B -> C yields A -> C and B -> C.
-- Muted cycle members have no outgoing edge and can still be terminal targets.
CREATE TEMP TABLE benchmark_canonical_aliases AS
WITH RECURSIVE resolved AS (
    SELECT a.tag_domain_id, a.aliased_id, a.alias_id AS canonical_id
    FROM benchmark_aliases a
    WHERE NOT EXISTS (
        SELECT FROM benchmark_aliases next
        WHERE next.tag_domain_id = a.tag_domain_id AND next.aliased_id = a.alias_id
    )
    UNION
    SELECT a.tag_domain_id, a.aliased_id, r.canonical_id
    FROM resolved r
    JOIN benchmark_aliases a ON a.tag_domain_id = r.tag_domain_id AND a.alias_id = r.aliased_id
)
SELECT * FROM resolved;

-- Reject conflicting terminal targets across subscribed sets instead of picking one.
ALTER TABLE benchmark_canonical_aliases ADD PRIMARY KEY (tag_domain_id, aliased_id);
ANALYZE benchmark_canonical_aliases;

-- Only canonical, distinct, non-reflexive edges should enter the benchmark graph.
CREATE TEMP TABLE benchmark_rules AS
WITH rules AS (
    SELECT tag_domain_id, 'parent' AS kind, child_id AS src, parent_id AS dst FROM tag_parents
    UNION ALL
    SELECT tag_domain_id, 'sibling', older_id, younger_id FROM tag_siblings
), normalized AS (
    SELECT r.tag_domain_id, r.kind,
           coalesce(a.canonical_id, r.src) AS src,
           coalesce(b.canonical_id, r.dst) AS dst
    FROM rules r
    LEFT JOIN benchmark_canonical_aliases a ON a.tag_domain_id = r.tag_domain_id AND a.aliased_id = r.src
    LEFT JOIN benchmark_canonical_aliases b ON b.tag_domain_id = r.tag_domain_id AND b.aliased_id = r.dst
)
SELECT DISTINCT tag_domain_id, kind, src, dst FROM normalized WHERE src <> dst;

CREATE UNIQUE INDEX ON benchmark_rules (tag_domain_id, kind, src, dst);
CREATE INDEX ON benchmark_rules (tag_domain_id, kind, dst, src);
ANALYZE benchmark_rules;

-- Resolve only the requested records. Keep the original explicit mappings intact.
CREATE TEMP VIEW benchmark_active_tags AS
SELECT DISTINCT m.record_id, m.tag_domain_id, coalesce(a.canonical_id, m.tag_id) AS tag_id
FROM active_tag_mappings m
LEFT JOIN benchmark_canonical_aliases a ON a.tag_domain_id = m.tag_domain_id AND a.aliased_id = m.tag_id;

-- Expand each kind independently. A sibling chain A > B > C makes A suppress
-- C even on records that never had B. A parent edge never implies suppression.
CREATE TEMP TABLE benchmark_paths AS
WITH RECURSIVE paths AS (
    SELECT tag_domain_id, kind, src, dst FROM benchmark_rules
    UNION
    SELECT p.tag_domain_id, p.kind, p.src, r.dst
    FROM paths p
    JOIN benchmark_rules r ON r.tag_domain_id = p.tag_domain_id AND r.kind = p.kind AND r.src = p.dst
)
SELECT * FROM paths;

CREATE UNIQUE INDEX ON benchmark_paths (tag_domain_id, kind, src, dst);
ANALYZE benchmark_paths;

-- Only revisit parent support when a sibling actually removes a candidate.
-- Recompute from all candidates so a formerly suppressed tag can return when
-- the older tag loses its only supporting child.
CREATE FUNCTION pg_temp.benchmark_visible(domain_id smallint, direct_ids bigint[], candidates bigint[])
    RETURNS bigint[]
    LANGUAGE plpgsql
    STABLE AS
$$
DECLARE
    visible      bigint[] := candidates;
    next_visible bigint[];
BEGIN
    IF NOT EXISTS (
        SELECT FROM benchmark_paths
        WHERE tag_domain_id = domain_id AND kind = 'sibling'
          AND src = ANY(candidates) AND dst = ANY(candidates)
    ) THEN
        RETURN candidates;
    END IF;

    -- In an acyclic dependency graph each pass settles at least one more level.
    FOR step IN 1..cardinality(candidates) + 1 LOOP
        next_visible := ARRAY(
            SELECT tag FROM unnest(candidates) AS t(tag)
            WHERE (tag = ANY(direct_ids) OR EXISTS (
                SELECT FROM benchmark_rules
                WHERE tag_domain_id = domain_id AND kind = 'parent' AND dst = tag AND src = ANY(visible)
            ))
            AND NOT EXISTS (
                SELECT FROM benchmark_paths
                WHERE tag_domain_id = domain_id AND kind = 'sibling' AND dst = tag AND src = ANY(visible)
            )
            ORDER BY tag
        );
        IF next_visible = visible THEN
            RETURN visible;
        END IF;
        visible := next_visible;
    END LOOP;
    RAISE EXCEPTION 'Parent and sibling rules did not converge in domain %', domain_id;
END;
$$;

-- Restrict the mapping scan to the requested batch before expanding parents.
CREATE FUNCTION pg_temp.benchmark_resolve_tags(record_ids bigint[])
    RETURNS TABLE
            (
                record_id     bigint,
                tag_domain_id smallint,
                tag_id        bigint
            )
LANGUAGE sql STABLE AS $$
    WITH direct AS MATERIALIZED (
        SELECT * FROM benchmark_active_tags WHERE record_id = ANY(record_ids)
    ), expanded AS (
        SELECT d.record_id, d.tag_domain_id, d.tag_id, true AS explicit_tag FROM direct d
        UNION ALL
        SELECT d.record_id, d.tag_domain_id, p.dst, false
        FROM direct d
        JOIN benchmark_paths p ON p.tag_domain_id = d.tag_domain_id AND p.kind = 'parent' AND p.src = d.tag_id
    )
    SELECT e.record_id, e.tag_domain_id, unnest(pg_temp.benchmark_visible(
        e.tag_domain_id,
        array_agg(e.tag_id) FILTER (WHERE explicit_tag),
        array_agg(DISTINCT e.tag_id ORDER BY e.tag_id)
    ))
    FROM expanded e
    GROUP BY e.record_id, e.tag_domain_id;
$$;
