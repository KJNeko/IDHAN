-- Run against a disposable database. Sequence values may advance.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

DO
$$
    DECLARE
        d             smallint;
        s             integer;
        r             integer;
        ids           integer[];
        original      tid;
        edge          tid;
        g             tag_graphs;
        owner         integer;
        owner_column  text;
        relation      text;
        unchanged     boolean;
        target_column text;
        matched       integer;
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        INSERT INTO tag_relationship_set_domains VALUES (s, d);
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
        INSERT INTO file_info(record_id, size, extension) VALUES (r, 1, 'jpg');
        SELECT array_agg(tag_id ORDER BY tag_id)
        INTO ids
        FROM createbatchtags(array_fill('shared_refresh'::text, ARRAY [9]),
                             ARRAY ['a','b','c','d','e','f','g','h','i']);
        INSERT INTO tag_mappings VALUES (r, ids[1], d), (r, ids[2], d), (r, ids[9], d);

        SELECT ctid
        INTO STRICT original
        FROM active_tag_mappings
        WHERE tag_domain_id = d
          AND record_id = r
          AND tag_id = ids[1];
        UPDATE tag_mappings
        SET tag_id = CASE WHEN tag_id = ids[9] THEN ids[8] ELSE tag_id END
        WHERE tag_domain_id = d
          AND record_id = r;
        ASSERT (SELECT ctid = original
                FROM active_tag_mappings
                WHERE tag_domain_id = d
                  AND record_id = r
                  AND tag_id = ids[1]);
        ASSERT EXISTS (SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[8]);

        -- A direct partition write uses the same filter as the parent table.
        EXECUTE format('UPDATE %I SET tag_id = tag_id WHERE record_id = $1', 'tag_mappings_domain_' || d)
            USING r;
        ASSERT (SELECT ctid = original
                FROM active_tag_mappings
                WHERE tag_domain_id = d
                  AND record_id = r
                  AND tag_id = ids[1]);

        -- Changes in this graph must never invoke the whole-record resolver.
        CREATE OR REPLACE FUNCTION resolve_mapping_batch(d smallint, ids integer[], local_stage boolean, new_inputs boolean)
            RETURNS SETOF display_delta
            LANGUAGE plpgsql AS
        $guard$
        BEGIN
            RAISE EXCEPTION 'Unnecessary whole-record refresh';
        END;
        $guard$;

        INSERT INTO tag_relationship_aliases VALUES (s, ids[1], ids[3]), (s, ids[2], ids[3]);
        INSERT INTO tag_relationship_parents VALUES (s, ids[3], ids[4]), (s, ids[4], ids[5]), (s, ids[8], ids[5]);
        UPDATE tag_relationship_aliases
        SET target_tag_id = ids[6]
        WHERE relationship_set_id = s AND source_tag_id = ids[1];
        ASSERT (SELECT display_count = 1 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[3]);
        INSERT INTO tag_relationship_aliases VALUES (s, ids[3], ids[7]);
        ASSERT (SELECT array_agg(tag_id ORDER BY tag_id) FROM active_tag_mappings_final WHERE tag_domain_id = d)
            = ids[4:8];
        DELETE FROM tag_relationship_parents WHERE relationship_set_id = s AND child_tag_id = ids[3];
        ASSERT (SELECT array_agg(tag_id ORDER BY tag_id) FROM active_tag_mappings_final WHERE tag_domain_id = d)
            = ids[5:8];
        DELETE FROM tag_relationship_aliases WHERE relationship_set_id = s;
        DELETE FROM tag_relationship_parents WHERE relationship_set_id = s;
        ASSERT (SELECT array_agg(tag_id ORDER BY tag_id) FROM active_tag_mappings_final WHERE tag_domain_id = d)
            = ARRAY [ids[1], ids[2], ids[8]];

        -- A direct assignment survives both the addition and loss of parent support.
        SELECT ctid
        INTO STRICT original
        FROM resolved_tag_mappings
        WHERE tag_domain_id = d
          AND record_id = r
          AND tag_id = ids[8];
        INSERT INTO tag_relationship_parents VALUES (s, ids[1], ids[8]);
        DELETE FROM tag_relationship_parents WHERE relationship_set_id = s;
        ASSERT (SELECT ctid = original AND set_direct AND final_visible
                FROM resolved_tag_mappings
                WHERE tag_domain_id = d
                  AND record_id = r
                  AND tag_id = ids[8]);

        -- Unchanged edges keep their physical graph rows even in mixed updates.
        FOR g IN SELECT * FROM tag_graphs WHERE tag_domain_id = d OR relationship_set_id = s
            LOOP
                SELECT source_table, x.owner_column
                INTO STRICT relation, owner_column
                FROM tag_graph_sources x
                WHERE stage = g.stage
                  AND edge_label = 'ALIAS';
                owner := coalesce(g.tag_domain_id, g.relationship_set_id);
                EXECUTE format('INSERT INTO %I VALUES ($1, $2, $3), ($1, $4, $5)', relation)
                    USING owner, ids[3], ids[4], ids[5], ids[6];
                SELECT revision INTO g.revision FROM tag_graphs WHERE graph_id = g.graph_id;
                EXECUTE format('UPDATE %I SET target_tag_id = target_tag_id WHERE %I = $1', relation, owner_column)
                    USING owner;
                ASSERT (SELECT revision = g.revision FROM tag_graphs WHERE graph_id = g.graph_id);
                EXECUTE format('SELECT ctid FROM %I."ALIAS" WHERE start_id =
                        ag_catalog._graphid(ag_catalog._label_id($1, ''Tag''), $2::bigint + 2147483649)', g.graph_name)
                    INTO STRICT edge USING g.graph_name, ids[3];
                EXECUTE format('UPDATE %I SET target_tag_id = CASE WHEN source_tag_id = $2 THEN $3 ELSE target_tag_id END
                        WHERE %I = $1', relation, owner_column)
                    USING owner, ids[5], ids[7];
                EXECUTE format('SELECT EXISTS (SELECT FROM %I."ALIAS" WHERE ctid = $1)', g.graph_name)
                    INTO unchanged USING edge;
                ASSERT unchanged;
                ASSERT (SELECT revision = g.revision + 1 FROM tag_graphs WHERE graph_id = g.graph_id);
                EXECUTE format('DELETE FROM %I WHERE %I = $1', relation, owner_column) USING owner;
            END LOOP;

        -- Every relationship table must skip both compilation and graph writes
        -- when an UPDATE matches rows but does not change their values.
        INSERT INTO tag_domain_aliases VALUES (d, ids[9], ids[2]);
        INSERT INTO tag_domain_parents VALUES (d, ids[3], ids[4]);
        INSERT INTO tag_domain_siblings VALUES (d, ids[5], ids[6]);
        INSERT INTO tag_relationship_aliases VALUES (s, ids[9], ids[2]);
        INSERT INTO tag_relationship_parents VALUES (s, ids[3], ids[4]);
        INSERT INTO tag_relationship_siblings VALUES (s, ids[5], ids[6]);
        CREATE OR REPLACE FUNCTION edit_program(p integer, k text, keys integer[])
            RETURNS void
            LANGUAGE plpgsql AS
        $guard$
        BEGIN
            RAISE EXCEPTION 'Unnecessary program edit';
        END;
        $guard$;
        FOR g IN SELECT * FROM tag_graphs WHERE tag_domain_id = d OR relationship_set_id = s
            LOOP
                owner := coalesce(g.tag_domain_id, g.relationship_set_id);
                FOR relation, owner_column, target_column IN
                    SELECT source_table, x.owner_column, to_column FROM tag_graph_sources x WHERE stage = g.stage
                    LOOP
                        EXECUTE format('UPDATE %1$I SET %2$I = %2$I WHERE %3$I = $1', relation, target_column,
                                       owner_column)
                            USING owner;
                        GET DIAGNOSTICS matched = ROW_COUNT;
                        ASSERT matched = 1;
                        ASSERT (SELECT revision = g.revision FROM tag_graphs WHERE graph_id = g.graph_id);
                    END LOOP;
            END LOOP;
    END;
$$;
ROLLBACK;
