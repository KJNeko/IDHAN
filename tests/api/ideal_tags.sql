-- Cover nullable identities, shared rules, duplicate support and queued chains.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan,public,ag_catalog;
SET LOCAL plpgsql.check_asserts = on;
DO
$$
    DECLARE
        d     smallint;
        c     smallint;
        s     integer;
        r     integer;
        ids   integer[];
        graph name;
        n     integer;
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        INSERT INTO tag_relationship_set_domains VALUES (s, d);
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
        INSERT INTO file_clusters(folder_path) VALUES (gen_random_uuid()::text) RETURNING cluster_id INTO c;
        INSERT INTO file_info(record_id, size, extension, cluster_id, cluster_store_time)
        VALUES (r, 1, 'jpg', c, now());
        SELECT array_agg(tag_id ORDER BY tag_id)
        INTO ids
        FROM createbatchtags(
                array_fill('ideal'::text, ARRAY [5008]), ARRAY(SELECT i::text FROM generate_series(1, 5008) i));
        INSERT INTO tag_mappings VALUES (r, ids[1], d), (r, ids[2], d);
        ASSERT NOT EXISTS(SELECT FROM active_tag_mappings WHERE tag_domain_id = d AND ideal_id IS NOT NULL);
        BEGIN
            UPDATE active_tag_mappings SET ideal_id=tag_id WHERE tag_domain_id = d;
            RAISE EXCEPTION 'Expected identity aliases to fail';
        EXCEPTION
            WHEN check_violation THEN NULL;
        END;

        -- Cross the asynchronous threshold, then publish a known baseline.
        INSERT INTO tag_relationship_aliases SELECT s, ids[i], ids[5008] FROM generate_series(7, 5007) i;
        PERFORM rebuild_effective_tag_graph(d);
        SELECT graph_name INTO graph FROM tag_graphs WHERE tag_domain_id = d AND stage = 'effective';
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]);
        ASSERT (SELECT ideal_id FROM active_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[1]) = ids[2];
        ASSERT (SELECT tag_id FROM resolved_tag_mappings WHERE tag_domain_id = d) = ids[2];
        ASSERT (SELECT display_count = 1 AND storage_count = 1
                FROM tag_counts
                WHERE tag_domain_id = d AND tag_id = ids[2]);
        UPDATE tag_domain_aliases SET target_tag_id=ids[3] WHERE tag_domain_id = d AND source_tag_id = ids[1];
        ASSERT (SELECT ideal_id FROM active_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[1]) = ids[3];
        ASSERT (SELECT display_count = 1 AND storage_count = 0
                FROM tag_counts
                WHERE tag_domain_id = d AND tag_id = ids[3]);
        EXECUTE format('SELECT count(*) FROM ag_catalog.cypher(%L,$q$
        MATCH (a:Tag)-[:ALIAS]->(b:Tag) WHERE a.tag_id=%s AND b.tag_id=%s RETURN b.tag_id
        $q$) AS t(id ag_catalog.agtype)', graph, ids[1], ids[3]) INTO n;
        ASSERT n = 1;
        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d;
        ASSERT NOT EXISTS(SELECT FROM active_tag_mappings WHERE tag_domain_id = d AND ideal_id IS NOT NULL);
        ASSERT NOT EXISTS(SELECT FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[3]);
        ASSERT (SELECT built_revision = revision FROM tag_graphs WHERE tag_domain_id = d AND stage = 'effective');

        INSERT INTO tag_relationship_aliases VALUES (s, ids[1], ids[3]);
        ASSERT (SELECT ideal_id FROM active_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[1]) = ids[3];
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[4]);
        ASSERT (SELECT ideal_id FROM active_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[1]) = ids[4];
        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d;
        ASSERT (SELECT ideal_id FROM active_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[1]) = ids[3];

        INSERT INTO tag_relationship_aliases VALUES (s, ids[3], ids[4]);
        PERFORM rebuild_effective_tag_graph(d);
        ASSERT (SELECT ideal_id FROM active_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[1]) = ids[4];
        INSERT INTO tag_mappings VALUES (r, ids[3], d);
        ASSERT (SELECT ideal_id FROM active_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[3]) = ids[4];
        INSERT INTO tag_domain_parents VALUES (d, ids[4], ids[5]);
        INSERT INTO tag_domain_siblings VALUES (d, ids[5], ids[2]);
        PERFORM rebuild_effective_tag_graph(d);
        ASSERT (SELECT array_agg(tag_id ORDER BY tag_id) FROM resolved_tag_mappings WHERE tag_domain_id = d) =
               ARRAY [ids[4],ids[5]];
        DELETE FROM tag_relationship_aliases WHERE relationship_set_id = s AND source_tag_id = ids[3];
        PERFORM rebuild_effective_tag_graph(d);
        ASSERT (SELECT array_agg(tag_id ORDER BY tag_id) FROM resolved_tag_mappings WHERE tag_domain_id = d) =
               ARRAY [ids[2],ids[3]];
        ASSERT (SELECT ideal_id IS NULL FROM active_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[3]);
    END;
$$;
ROLLBACK;
