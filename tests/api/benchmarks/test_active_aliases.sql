\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = pg_temp;
SET LOCAL plpgsql.check_asserts = on;

CREATE TEMP TABLE tag_aliases
(
    tag_domain_id smallint,
    aliased_id    bigint,
    alias_id      bigint
);
CREATE TEMP TABLE tag_parents
(
    tag_domain_id smallint,
    child_id      bigint,
    parent_id     bigint
);
CREATE TEMP TABLE tag_siblings
(
    tag_domain_id smallint,
    older_id      bigint,
    younger_id    bigint
);
CREATE TEMP TABLE active_tag_mappings
(
    record_id     bigint,
    tag_domain_id smallint,
    tag_id        bigint
);

-- 1 -> 2 -> 3 and 4 -> 5. Mute 6 <-> 7 but preserve 8 -> 6.
INSERT INTO tag_aliases VALUES (1,1,2), (1,2,3), (1,4,5), (1,6,7), (1,7,6), (1,8,6), (2,1,9);
INSERT INTO tag_parents VALUES (1,1,4), (1,2,5), (1,1,3), (2,1,4);
INSERT INTO tag_siblings VALUES (1,8,1), (1,6,3), (1,1,2);
INSERT INTO active_tag_mappings VALUES (10,1,1), (10,1,2), (10,1,3), (10,1,8), (10,1,7), (10,2,1);

-- 20 implies 21 (explicit), aliased to 22 (rating:explicit).
-- 22 suppresses 23 (questionable) and transitively 24 (safe).
INSERT INTO tag_aliases VALUES (3,21,22);
INSERT INTO tag_parents VALUES (3,20,21), (3,22,25), (3,23,26), (3,27,26), (3,26,28);
INSERT INTO tag_siblings VALUES (3,21,23), (3,23,24), (3,26,29);
INSERT INTO active_tag_mappings VALUES
    (11,3,20), (11,3,23), (11,3,24), (11,3,29),
    (12,3,20), (12,3,24),
    (13,3,20), (13,3,23), (13,3,27), (13,3,29),
    (14,3,20), (14,3,23), (14,3,26);

\ir active_aliases.sql

DO $$
BEGIN
    ASSERT (SELECT count(*) FROM benchmark_canonical_aliases) = 6;
    ASSERT (SELECT count(*) FROM benchmark_rules WHERE tag_domain_id IN (1,2)) = 3;
    ASSERT EXISTS (SELECT FROM benchmark_rules WHERE (tag_domain_id, kind, src, dst) = (1,'parent',3,5));
    ASSERT EXISTS (SELECT FROM benchmark_rules WHERE (tag_domain_id, kind, src, dst) = (1,'sibling',6,3));
    ASSERT EXISTS (SELECT FROM benchmark_rules WHERE (tag_domain_id, kind, src, dst) = (2,'parent',9,4));
    ASSERT (SELECT array_agg(tag_id ORDER BY tag_id) FROM benchmark_active_tags WHERE tag_domain_id = 1) =
           ARRAY [3,6,7]::bigint[];
    ASSERT (SELECT tag_id FROM benchmark_active_tags WHERE tag_domain_id=2) = 9;
    ASSERT (SELECT array_agg(tag_id ORDER BY tag_id)
            FROM pg_temp.benchmark_resolve_tags(ARRAY [10]::bigint[])
            WHERE tag_domain_id = 1) = ARRAY [6,7]::bigint[];
    ASSERT (SELECT array_agg(tag_id ORDER BY tag_id)
            FROM pg_temp.benchmark_resolve_tags(ARRAY [10]::bigint[])
            WHERE tag_domain_id = 2) = ARRAY [4,9]::bigint[];
    ASSERT (SELECT array_agg(tag_id ORDER BY tag_id) FROM pg_temp.benchmark_resolve_tags(ARRAY [11]::bigint[])) =
           ARRAY [20,22,25,29]::bigint[];
    ASSERT (SELECT array_agg(tag_id ORDER BY tag_id) FROM pg_temp.benchmark_resolve_tags(ARRAY [12]::bigint[])) =
           ARRAY [20,22,25]::bigint[];
    ASSERT (SELECT array_agg(tag_id ORDER BY tag_id) FROM pg_temp.benchmark_resolve_tags(ARRAY [13]::bigint[])) =
           ARRAY [20,22,25,26,27,28]::bigint[];
    ASSERT (SELECT array_agg(tag_id ORDER BY tag_id) FROM pg_temp.benchmark_resolve_tags(ARRAY [14]::bigint[])) =
           ARRAY [20,22,25,26,28]::bigint[];
END;
$$;
ROLLBACK;
