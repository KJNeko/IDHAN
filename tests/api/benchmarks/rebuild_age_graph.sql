-- PG18 + AGE 1.7.0. Run active_aliases.sql first in the same fresh session.
-- Run this whole script in one connection. It refuses to overwrite an existing
-- graph. Leave ROLLBACK for repeatable trials, or use COMMIT to keep a new graph.
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;

-- The alias snapshot has already canonicalized both endpoints and removed
-- duplicate and reflexive edges. Keep domains separate during traversal.
CREATE TEMP TABLE domain_rules ON COMMIT DROP AS
SELECT kind, src, dst
FROM benchmark_rules
WHERE tag_domain_id = 13;

-- Mute direct edges inside cycles. Preserve edges entering or leaving a cycle.
DELETE FROM pg_temp.domain_rules r
USING benchmark_paths p
WHERE p.tag_domain_id = 13 AND p.kind = r.kind AND p.src = r.dst AND p.dst = r.src;

-- Keep a SQL reference result for validation before and after loading AGE.
CREATE TEMP TABLE expected_paths ON COMMIT DROP AS
WITH RECURSIVE paths AS (
    SELECT kind, src, dst FROM domain_rules
    UNION
    SELECT p.kind, p.src, r.dst
    FROM paths p JOIN domain_rules r ON r.kind = p.kind AND r.src = p.dst
)
SELECT * FROM paths;

DO $validate$
BEGIN
    IF NOT EXISTS (SELECT FROM domain_rules) THEN
        RAISE EXCEPTION 'No usable rules for domain 13';
    END IF;
    IF EXISTS (
        SELECT FROM expected_paths s JOIN expected_paths p ON p.src = s.dst AND p.dst = s.src
        WHERE s.kind = 'sibling' AND p.kind = 'parent'
    ) THEN
        RAISE EXCEPTION 'A tag would suppress a child that implies it';
    END IF;
END;
$validate$;

-- AGE creates the graph schema and supplies graph IDs through column defaults.
SELECT create_graph('idhan_bench_13');
SELECT create_vlabel('idhan_bench_13', 'Tag');
SELECT create_elabel('idhan_bench_13', 'PARENT');
SELECT create_elabel('idhan_bench_13', 'SUPPRESSES');

-- Bulk loading label tables is specific to the AGE version used in this test.
INSERT INTO idhan_bench_13."Tag" (properties)
SELECT agtype_build_map('tag_id', tag_id)
FROM (SELECT src AS tag_id FROM domain_rules UNION SELECT dst FROM domain_rules) tags;

CREATE TEMP TABLE vertex_ids ON COMMIT DROP AS
SELECT id, (properties::text::jsonb ->> 'tag_id')::bigint AS tag_id
FROM idhan_bench_13."Tag";
ALTER TABLE vertex_ids ADD PRIMARY KEY (tag_id);
ANALYZE vertex_ids;

INSERT INTO idhan_bench_13."PARENT" (start_id, end_id)
SELECT a.id, b.id
FROM domain_rules r
JOIN vertex_ids a ON a.tag_id = r.src
JOIN vertex_ids b ON b.tag_id = r.dst
WHERE r.kind = 'parent';

INSERT INTO idhan_bench_13."SUPPRESSES" (start_id, end_id)
SELECT a.id, b.id
FROM domain_rules r
JOIN vertex_ids a ON a.tag_id = r.src
JOIN vertex_ids b ON b.tag_id = r.dst
WHERE r.kind = 'sibling';

ANALYZE idhan_bench_13."Tag", idhan_bench_13."PARENT", idhan_bench_13."SUPPRESSES";

-- Keep the AGE search path available during REFRESH MATERIALIZED VIEW.
CREATE FUNCTION idhan_bench_13.direct_rules()
    RETURNS TABLE
            (
                kind text,
                src  bigint,
                dst  bigint
            )
LANGUAGE sql VOLATILE SET search_path = pg_catalog, ag_catalog AS $fn$
SELECT 'parent'::text, a::bigint, b::bigint
    FROM cypher('idhan_bench_13', $$
        MATCH (child:Tag)-[:PARENT]->(parent:Tag)
        RETURN child.tag_id, parent.tag_id
    $$) AS e(a agtype, b agtype)
    UNION ALL
SELECT 'sibling'::text, a::bigint, b::bigint
    FROM cypher('idhan_bench_13', $$
        MATCH (older:Tag)-[:SUPPRESSES]->(younger:Tag)
        RETURN older.tag_id, younger.tag_id
    $$) AS e(a agtype, b agtype)
$fn$;

CREATE MATERIALIZED VIEW idhan_bench_13.paths AS
WITH RECURSIVE edges AS MATERIALIZED (
    SELECT * FROM idhan_bench_13.direct_rules()
), paths AS (
    SELECT kind, src, dst FROM edges
    UNION
    SELECT p.kind, p.src, e.dst
    FROM paths p JOIN edges e ON e.kind = p.kind AND e.src = p.dst
)
SELECT * FROM paths;

CREATE UNIQUE INDEX ON idhan_bench_13.paths (kind, src, dst);
CREATE INDEX ON idhan_bench_13.paths (kind, dst, src);
ANALYZE idhan_bench_13.paths;

-- Compare the actual closure with the expected closure of the cleaned rules.
DO $verify$
BEGIN
    IF EXISTS (
        SELECT FROM expected_paths expected FULL JOIN idhan_bench_13.paths actual USING (kind, src, dst)
        WHERE expected.src IS NULL OR actual.src IS NULL
    ) THEN
        RAISE EXCEPTION 'AGE paths differ from the cleaned relationship rules';
    END IF;
END;
$verify$;

SELECT (SELECT count(*) FROM vertex_ids) AS vertices,
       (SELECT count(*) FROM domain_rules) AS direct_rules,
       count(*) FILTER (WHERE kind = 'parent') AS parent_pairs,
       count(*) FILTER (WHERE kind = 'sibling') AS suppression_pairs,
       pg_size_pretty(pg_total_relation_size('idhan_bench_13.paths')) AS indexed_size
FROM idhan_bench_13.paths;

ROLLBACK;
