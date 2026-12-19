-- Run on the disposable database. Check synchronous maintenance in the writing transaction.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

DO
$$
    DECLARE
        d              smallint;
        other          smallint;
        shared         integer;
        ids            integer[];
        partition_name text;
        pairs          integer[][];
        untouched      tid;
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO other;
        partition_name := 'active_tag_mappings_domain_' || d;
        ASSERT (SELECT relkind = 'r' FROM pg_class WHERE oid = partition_name::regclass);
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(array_fill('domain_alias'::text, ARRAY [6]), ARRAY ['a','b','c','d','e','f']);

        -- A shared C → D must not extend the domain's A → B → C.
        INSERT INTO tag_relationship_sets(name)
        VALUES (gen_random_uuid()::text)
        RETURNING relationship_set_id INTO shared;
        INSERT INTO tag_relationship_aliases VALUES (shared, ids[3], ids[4]);
        INSERT INTO tag_relationship_set_domains VALUES (shared, d);
        ASSERT NOT EXISTS (SELECT FROM flattened_tag_aliases WHERE tag_domain_id = d);
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]), (d, ids[2], ids[3]), (other, ids[1], ids[5]);
        SELECT array_agg(ARRAY [source_tag_id,ideal_id] ORDER BY source_tag_id)
        INTO pairs
        FROM flattened_tag_aliases
        WHERE tag_domain_id = d;
        ASSERT pairs = ARRAY [[ids[1],ids[3]],[ids[2],ids[3]]];
        SELECT a.ctid
        INTO STRICT untouched
        FROM program_aliases a
                 JOIN domain_programs p
                      ON a.program_id = p.local_program
        WHERE p.tag_domain_id = other
          AND a.src = ids[1]
          AND a.ideal = ids[5];

        UPDATE tag_domain_aliases SET target_tag_id=ids[5] WHERE tag_domain_id = d AND source_tag_id = ids[2];
        ASSERT (SELECT ideal_id = ids[5] FROM flattened_tag_aliases WHERE tag_domain_id = d AND source_tag_id = ids[1]);
        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d AND source_tag_id = ids[2];
        ASSERT (SELECT ideal_id = ids[2] FROM flattened_tag_aliases WHERE tag_domain_id = d);

        BEGIN
            INSERT INTO tag_domain_aliases VALUES (d, ids[2], ids[5]), (d, ids[5], ids[6]), (d, ids[6], ids[2]);
            RAISE EXCEPTION 'Invalid cycle accepted';
        EXCEPTION
            WHEN raise_exception THEN
                IF SQLERRM NOT LIKE 'Cycle detected%' THEN RAISE; END IF;
        END;
        ASSERT (SELECT source_tag_id = ids[1] AND ideal_id = ids[2] FROM flattened_tag_aliases WHERE tag_domain_id = d);
        INSERT INTO tag_domain_aliases VALUES (d, ids[2], ids[5]), (d, ids[5], ids[6]), (other, ids[6], ids[2]);
        ASSERT (SELECT count(*) FROM flattened_tag_aliases WHERE tag_domain_id = d AND ideal_id = ids[6]) = 3;
        ASSERT (SELECT ideal_id = ids[2]
                FROM flattened_tag_aliases
                WHERE tag_domain_id = other AND source_tag_id = ids[6]);
        ASSERT (SELECT a.ctid = untouched
                FROM program_aliases a
                         JOIN domain_programs p
                              ON a.program_id = p.local_program
                WHERE p.tag_domain_id = other
                  AND a.src = ids[1]);
        -- Removing multiple links together must repair all incoming paths.
        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d AND source_tag_id IN (ids[2], ids[5]);
        ASSERT (SELECT ideal_id = ids[2] FROM flattened_tag_aliases WHERE tag_domain_id = d);
        ASSERT NOT EXISTS (SELECT
                           FROM (SELECT source_tag_id, ideal_id FROM flattened_tag_aliases WHERE tag_domain_id = d) f
                                    FULL JOIN flatten_domain_aliases(d) expected USING (source_tag_id)
                           WHERE f.ideal_id IS DISTINCT FROM expected.ideal_id);

        DELETE FROM tag_domains WHERE tag_domain_id = d;
        ASSERT to_regclass(partition_name) IS NULL;
        ASSERT to_regclass('active_tag_mappings_domain_' || other) IS NOT NULL;
    END;
$$;
ROLLBACK;
