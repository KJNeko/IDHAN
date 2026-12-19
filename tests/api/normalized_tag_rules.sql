-- Run on the disposable database. Sequence values may advance.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

DO
$$
    DECLARE
        d         smallint;
        other     smallint;
        ids       integer[];
        shared    integer;
        untouched tid;
    BEGIN
        INSERT INTO tag_domains(domain_name, mute_tag_cycles)
        VALUES (gen_random_uuid()::text, true)
        RETURNING tag_domain_id INTO d;
        INSERT INTO tag_domains(domain_name, mute_tag_cycles)
        VALUES (gen_random_uuid()::text, true)
        RETURNING tag_domain_id INTO other;
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(array_fill('normalized'::text, ARRAY [7]), ARRAY ['a','b','c','d','e','f','g']);

        -- A → B → C and D → E collapse two distinct parent rules into C → E.
        INSERT INTO tag_domain_parents VALUES (d, ids[1], ids[4]), (d, ids[3], ids[5]), (other, ids[1], ids[4]);
        SELECT ctid INTO STRICT untouched FROM domain_rule_support WHERE tag_domain_id = other;
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]), (d, ids[2], ids[3]), (d, ids[4], ids[5]);
        ASSERT (SELECT child_tag_id = ids[3] AND parent_tag_id = ids[5]
                FROM normalized_tag_parents
                WHERE tag_domain_id = d);
        DELETE FROM tag_domain_parents WHERE tag_domain_id = d AND child_tag_id = ids[3];
        ASSERT (SELECT child_tag_id = ids[3] AND parent_tag_id = ids[5]
                FROM normalized_tag_parents
                WHERE tag_domain_id = d);

        -- Add suppressions after aliases. Suppressing oneself has no effect.
        INSERT INTO tag_domain_siblings VALUES (d, ids[1], ids[4]), (d, ids[3], ids[5]), (d, ids[1], ids[2]);
        ASSERT (SELECT older_id = ids[3] AND younger_id = ids[5]
                FROM normalized_tag_suppressions
                WHERE tag_domain_id = d);
        DELETE FROM tag_domain_siblings WHERE tag_domain_id = d AND older_id = ids[3];
        UPDATE tag_domain_aliases SET target_tag_id=ids[6] WHERE tag_domain_id = d AND source_tag_id = ids[2];
        ASSERT (SELECT older_id = ids[6] AND younger_id = ids[5]
                FROM normalized_tag_suppressions
                WHERE tag_domain_id = d);
        ASSERT (SELECT child_tag_id = ids[6] AND parent_tag_id = ids[5]
                FROM normalized_tag_parents
                WHERE tag_domain_id = d);
        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d AND source_tag_id = ids[4];
        ASSERT
            (SELECT count(*) FROM normalized_domain_rules WHERE tag_domain_id = d AND src = ids[6] AND dst = ids[4]) =
            2;

        -- F → D → E → F crosses rule kinds. Keep the incoming G → F.
        INSERT INTO tag_domain_parents VALUES (d, ids[4], ids[5]), (d, ids[7], ids[6]);
        INSERT INTO tag_domain_siblings VALUES (d, ids[5], ids[6]);
        ASSERT (SELECT count(*) FROM muted_domain_edges WHERE tag_domain_id = d) = 3;
        ASSERT (SELECT src = ids[7] AND dst = ids[6] FROM normalized_domain_rules WHERE tag_domain_id = d);
        INSERT INTO tag_domain_parents VALUES (d, ids[4], ids[6]);
        DELETE FROM tag_domain_siblings WHERE tag_domain_id = d AND older_id = ids[5];
        ASSERT (SELECT count(*) FROM muted_domain_edges WHERE tag_domain_id = d) = 2;
        DELETE FROM tag_domain_parents WHERE tag_domain_id = d AND parent_tag_id = ids[6] AND child_tag_id = ids[4];
        ASSERT NOT EXISTS (SELECT FROM muted_domain_edges WHERE tag_domain_id = d);
        ASSERT (SELECT count(*) FROM normalized_domain_rules WHERE tag_domain_id = d) = 4;

        -- Repointing B to D turns F → D into a self-edge. Removing B restores B → D.
        UPDATE tag_domain_aliases SET target_tag_id=ids[4] WHERE tag_domain_id = d AND source_tag_id = ids[2];
        ASSERT (SELECT count(*) FROM normalized_domain_rules WHERE tag_domain_id = d) = 2;
        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d AND source_tag_id = ids[2];
        ASSERT
            (SELECT count(*) FROM normalized_domain_rules WHERE tag_domain_id = d AND src = ids[2] AND dst = ids[4]) =
            2;
        ASSERT (SELECT ctid = untouched FROM domain_rule_support WHERE tag_domain_id = other);

        UPDATE tag_domain_siblings SET tag_domain_id=other WHERE tag_domain_id = d;
        ASSERT NOT EXISTS (SELECT FROM normalized_tag_suppressions WHERE tag_domain_id = d);
        ASSERT (SELECT count(*) FROM normalized_tag_suppressions WHERE tag_domain_id = other) = 2;
        INSERT INTO tag_relationship_sets(name)
        VALUES (gen_random_uuid()::text)
        RETURNING relationship_set_id INTO shared;
        INSERT INTO tag_relationship_aliases VALUES (shared, ids[2], ids[7]);
        INSERT INTO tag_relationship_parents VALUES (shared, ids[5], ids[7]);
        INSERT INTO tag_relationship_set_domains VALUES (shared, d);
        ASSERT EXISTS (SELECT FROM normalized_tag_parents WHERE tag_domain_id = d AND child_tag_id = ids[2]);
        ASSERT NOT EXISTS (SELECT FROM normalized_tag_parents WHERE tag_domain_id = d AND parent_tag_id = ids[7]);
        INSERT INTO tag_domain_parents VALUES (d, ids[4], ids[2]);
        ASSERT (SELECT count(*) FROM muted_domain_edges WHERE tag_domain_id = d) = 2;
        DELETE FROM tag_domains WHERE tag_domain_id = d;
        ASSERT NOT EXISTS (SELECT FROM domain_rule_support WHERE tag_domain_id = d);
        ASSERT NOT EXISTS (SELECT FROM muted_domain_edges WHERE tag_domain_id = d);
        ASSERT (SELECT count(*) FROM normalized_domain_rules WHERE tag_domain_id = other) = 3;
    END;
$$;
ROLLBACK;
