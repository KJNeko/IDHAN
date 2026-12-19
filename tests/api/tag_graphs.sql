-- Run against the disposable API database. Identity sequences can advance.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

DO
$$
    DECLARE
        d              smallint;
        other          smallint;
        s              integer;
        ids            integer[];
        local_graph    tag_graphs;
        external_graph tag_graphs;
        effective      tag_graphs;
        result         integer;
    BEGIN
        INSERT INTO tag_domains (domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO tag_domains (domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO other;
        INSERT INTO tag_relationship_sets (name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        SELECT * INTO STRICT local_graph FROM tag_graphs WHERE tag_domain_id = d AND stage = 'domain';
        SELECT * INTO STRICT effective FROM tag_graphs WHERE tag_domain_id = d AND stage = 'effective';
        SELECT * INTO STRICT external_graph FROM tag_graphs WHERE relationship_set_id = s;
        ASSERT effective.built_revision IS NULL;
        ASSERT NOT EXISTS (SELECT FROM tag_domain_relationship_sets WHERE tag_domain_id = d);
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(array_fill('graph'::text, ARRAY [5]), ARRAY ['a','b','c','d','e']);

        -- Removing one alias from a shared target must leave its other source intact.
        INSERT INTO tag_relationship_aliases VALUES (s, ids[1], ids[3]), (s, ids[2], ids[3]);
        DELETE FROM tag_relationship_aliases WHERE relationship_set_id = s AND source_tag_id = ids[1];
        EXECUTE format('SELECT count(*) FROM %I."ALIAS"', external_graph.graph_name) INTO result;
        ASSERT result = 1;
        DELETE FROM tag_relationship_aliases WHERE relationship_set_id = s;

        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]), (d, ids[2], ids[3]);
        ASSERT (SELECT revision FROM tag_graphs WHERE graph_id = local_graph.graph_id) = 2;
        INSERT INTO tag_domain_aliases
        VALUES (d, ids[1], ids[3])
        ON CONFLICT (tag_domain_id, source_tag_id) DO UPDATE SET target_tag_id = EXCLUDED.target_tag_id;
        EXECUTE format('SELECT count(*) FROM %I."ALIAS"', local_graph.graph_name) INTO result;
        ASSERT result = 2;
        EXECUTE format('SELECT count(*) FROM ag_catalog.cypher(%L, $cypher$
        MATCH (a:Tag)-[:ALIAS]->(b:Tag) WHERE b.tag_id = %s RETURN a.tag_id
        $cypher$) AS (id ag_catalog.agtype)', local_graph.graph_name, ids[3]) INTO result;
        ASSERT result = 2;
        INSERT INTO tag_domain_siblings VALUES (d, ids[1], ids[4]);
        EXECUTE format('SELECT count(*) FROM ag_catalog.cypher(%L, $cypher$
        MATCH (a:Tag)-[:SUPPRESSES]->(b:Tag) WHERE a.tag_id = %s AND b.tag_id = %s RETURN a
        $cypher$) AS (tag ag_catalog.agtype)', local_graph.graph_name, ids[1], ids[4]) INTO result;
        ASSERT result = 1;
        INSERT INTO tag_relationship_parents VALUES (s, ids[2], ids[5]);
        ASSERT NOT EXISTS (SELECT FROM tag_parents WHERE tag_domain_id = d);
        SELECT * INTO STRICT effective FROM tag_graphs WHERE graph_id = effective.graph_id;
        INSERT INTO tag_relationship_set_domains VALUES (s, d);
        ASSERT (SELECT revision FROM tag_graphs WHERE graph_id = effective.graph_id) = effective.revision + 1;
        INSERT INTO tag_domain_parents VALUES (d, ids[2], ids[5]);
        ASSERT (SELECT count(*) FROM tag_parents WHERE tag_domain_id = d) = 1;
        DELETE FROM tag_domain_parents WHERE tag_domain_id = d;
        ASSERT (SELECT count(*) FROM tag_parents WHERE tag_domain_id = d) = 1;
        SELECT * INTO STRICT effective FROM tag_graphs WHERE graph_id = effective.graph_id;
        UPDATE tag_relationship_parents SET child_tag_id = ids[1] WHERE relationship_set_id = s;
        ASSERT (SELECT revision FROM tag_graphs WHERE graph_id = effective.graph_id) = effective.revision + 1;
        ASSERT (SELECT revision FROM tag_graphs WHERE stage = 'effective' AND tag_domain_id = other) = 1;
        EXECUTE format('SELECT count(*) FROM ag_catalog.cypher(%L, $cypher$
        MATCH (a:Tag)-[:PARENT]->(b:Tag) WHERE a.tag_id = %s AND b.tag_id = %s RETURN a
        $cypher$) AS (tag ag_catalog.agtype)', external_graph.graph_name, ids[1], ids[5]) INTO result;
        ASSERT result = 1;
        EXECUTE format('SELECT count(*) FROM %I."Tag"', external_graph.graph_name) INTO result;
        ASSERT result = 2;
        EXECUTE format('SELECT count(*) FROM %I._ag_label_edge', effective.graph_name) INTO result;
        ASSERT result = 4;
        DELETE FROM tag_relationship_set_domains WHERE relationship_set_id = s;
        ASSERT NOT EXISTS (SELECT FROM tag_parents WHERE tag_domain_id = d);
        UPDATE tag_domain_siblings SET tag_domain_id = other WHERE tag_domain_id = d;
        EXECUTE format('SELECT count(*) FROM %I._ag_label_edge', local_graph.graph_name) INTO result;
        ASSERT result = 2;
        PERFORM rebuild_tag_graph(local_graph.graph_id);
        EXECUTE format('SELECT count(*) FROM %I._ag_label_edge', local_graph.graph_name) INTO result;
        ASSERT result = 2;
        INSERT INTO tag_relationship_set_domains VALUES (s, d);
        DELETE FROM tag_domains WHERE tag_domain_id = d;
        ASSERT NOT EXISTS (SELECT
                           FROM ag_catalog.ag_graph
                           WHERE name IN (local_graph.graph_name, effective.graph_name));
        ASSERT EXISTS (SELECT FROM ag_catalog.ag_graph WHERE name = external_graph.graph_name);
        INSERT INTO tag_relationship_set_domains VALUES (s, other);
        SELECT * INTO STRICT effective FROM tag_graphs WHERE stage = 'effective' AND tag_domain_id = other;
        DELETE FROM tag_relationship_sets WHERE relationship_set_id = s;
        ASSERT NOT EXISTS (SELECT FROM ag_catalog.ag_graph WHERE name = external_graph.graph_name);
        ASSERT (SELECT revision FROM tag_graphs WHERE graph_id = effective.graph_id) > effective.revision;
        ASSERT NOT EXISTS (SELECT FROM tag_relationship_set_domains WHERE relationship_set_id = s);
    END;
$$;
ROLLBACK;
