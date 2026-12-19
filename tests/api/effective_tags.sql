-- Direct relationship subscriptions, graph publication, rollback and deferred work.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;
SET LOCAL jit = off;
DO
$$
    DECLARE
        d                 smallint;
        s                 integer;
        conflicting       integer;
        ids               integer[];
        before_revision   bigint;
        graph_name_in_use name;
        matches           integer;
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        INSERT INTO tag_relationship_sets(name)
        VALUES (gen_random_uuid()::text)
        RETURNING relationship_set_id INTO conflicting;
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(array_fill('effective'::text, ARRAY [8]), ARRAY ['a','b','c','d','e','f','g','h']);
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]);
        -- The domain's a -> b wins over the set's a -> h, then b -> c -> d applies.
        INSERT INTO tag_relationship_aliases VALUES (s, ids[1], ids[8]), (s, ids[2], ids[3]), (s, ids[3], ids[4]);
        INSERT INTO tag_relationship_parents VALUES (s, ids[2], ids[5]), (s, ids[5], ids[6]);
        INSERT INTO tag_relationship_siblings VALUES (s, ids[6], ids[7]), (s, ids[7], ids[8]);
        INSERT INTO tag_relationship_set_domains VALUES (s, d);
        ASSERT (SELECT count(*) FROM effective_tag_aliases WHERE tag_domain_id = d AND target_tag_id = ids[4]) = 3;
        ASSERT EXISTS (SELECT
                       FROM effective_tag_parents
                       WHERE tag_domain_id = d
                         AND child_tag_id = ids[4]
                         AND parent_tag_id = ids[6]
                         AND NOT is_direct);
        ASSERT EXISTS (SELECT
                       FROM effective_tag_siblings
                       WHERE tag_domain_id = d AND older_id = ids[6] AND younger_id = ids[8]);
        SELECT graph_name, built_revision
        INTO graph_name_in_use,before_revision
        FROM tag_graphs
        WHERE tag_domain_id = d
          AND stage = 'effective';
        EXECUTE format('SELECT count(*) FROM ag_catalog.cypher(%L,$cypher$
        MATCH (a:Tag)-[:ALIAS]->(b:Tag)-[:PARENT]->(c:Tag)
        WHERE a.tag_id=%s AND c.tag_id=%s RETURN b.tag_id
        $cypher$) AS r(id ag_catalog.agtype)', graph_name_in_use, ids[1], ids[6]) INTO matches;
        ASSERT matches = 1;
        INSERT INTO tag_relationship_aliases VALUES (conflicting, ids[2], ids[8]);
        BEGIN
            INSERT INTO tag_relationship_set_domains VALUES (conflicting, d);
            RAISE EXCEPTION 'Expected conflicting shared rules to be rejected';
        EXCEPTION
            WHEN raise_exception THEN
                IF SQLERRM NOT LIKE 'Conflicting alias targets%' THEN RAISE; END IF;
        END;
        ASSERT (SELECT built_revision FROM tag_graphs WHERE graph_name = graph_name_in_use) = before_revision;
        DELETE FROM tag_relationship_set_domains WHERE tag_domain_id = d;
        ASSERT NOT EXISTS (SELECT FROM effective_tag_parents WHERE tag_domain_id = d);
        ASSERT (SELECT target_tag_id FROM effective_tag_aliases WHERE tag_domain_id = d) = ids[2];

        UPDATE tag_domains SET mute_tag_cycles= true WHERE tag_domain_id = d;
        INSERT INTO tag_domain_aliases VALUES (d, ids[2], ids[1]), (d, ids[3], ids[2]);
        ASSERT (SELECT source_tag_id FROM effective_tag_aliases WHERE tag_domain_id = d) = ids[3];
        INSERT INTO tag_domain_parents VALUES (d, ids[4], ids[5]), (d, ids[5], ids[4]), (d, ids[6], ids[4]);
        ASSERT (SELECT child_tag_id FROM effective_tag_parents WHERE tag_domain_id = d) = ids[6];
    END;
$$;

-- Exercise the worker's queue inside this transaction so a running server
-- cannot claim this domain between assertions.
DO
$$
    DECLARE
        d         smallint;
        ids       integer[];
        published bigint;
        result    text;
    BEGIN
        WHILE rebuild_next_tag_graph() = 'rebuilt'
            LOOP
                NULL;
            END LOOP;
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        SELECT array_agg(tag_id ORDER BY tag_id)
        INTO ids
        FROM createbatchtags(array_fill('queued'::text, ARRAY [5002]),
                             ARRAY(SELECT i::text FROM generate_series(1, 5002) i));
        INSERT INTO tag_domain_aliases SELECT d, ids[i], ids[5002] FROM generate_series(1, 5001) i;
        ASSERT NOT EXISTS (SELECT FROM effective_tag_aliases WHERE tag_domain_id = d);
        ASSERT rebuild_next_tag_graph() = 'rebuilt';
        SELECT built_revision INTO published FROM tag_graphs WHERE stage = 'effective' AND tag_domain_id = d;
        ASSERT (SELECT count(*) FROM effective_tag_aliases WHERE tag_domain_id = d) = 5001;

        INSERT INTO tag_domain_aliases VALUES (d, ids[5002], ids[1]);
        result := rebuild_next_tag_graph();
        ASSERT result LIKE 'Failed domain %Cycle detected%', result;
        ASSERT (SELECT built_revision = published AND failed_revision = revision
                FROM tag_graphs
                WHERE stage = 'effective'
                  AND tag_domain_id = d);
        ASSERT (SELECT count(*) FROM effective_tag_aliases WHERE tag_domain_id = d) = 5001;
        ASSERT rebuild_next_tag_graph() = 'idle';

        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d AND source_tag_id = ids[5002];
        ASSERT rebuild_next_tag_graph() = 'rebuilt';
        ASSERT (SELECT built_revision = revision AND revision > published AND failed_revision IS NULL AND
                       merge_error IS NULL
                FROM tag_graphs
                WHERE stage = 'effective'
                  AND tag_domain_id = d);
    END;
$$;
ROLLBACK;
