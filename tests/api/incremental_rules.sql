-- Run on a disposable database. Sequence values may advance.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan,public,ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

CREATE FUNCTION pg_temp.forbid_mapping_rebuild() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    RAISE EXCEPTION 'Unexpected full mapping refresh on parent deletion';
END;
$$;

-- Deleting an edge can leave an indirect path, another direct input,
-- or an explicit assignment supporting the same parent.
DO
$$
    DECLARE
        d       smallint;
        s       integer;
        first_r integer;
        other_r integer;
        ids     integer[];
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO first_r;
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO other_r;
        INSERT INTO file_info(record_id, size, extension) VALUES (first_r, 1, 'png'), (other_r, 1, 'png');
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(array_fill('parent_removal'::text, ARRAY [6]), ARRAY ['a','b','c','d','e','f']);

        -- A → B → C → D, plus A → C and E → C.
        INSERT INTO tag_domain_parents
        VALUES (d, ids[1], ids[2]),
               (d, ids[2], ids[3]),
               (d, ids[3], ids[4]),
               (d, ids[1], ids[3]),
               (d, ids[5], ids[3]);
        INSERT INTO tag_mappings
        VALUES (first_r, ids[1], d),
               (first_r, ids[5], d),
               (other_r, ids[1], d),
               (other_r, ids[4], d);
        -- The full resolver issues an INSERT even when the delta is empty.
        CREATE TRIGGER guard_rebuild
            BEFORE INSERT
            ON resolved_tag_mappings
            FOR EACH STATEMENT
        EXECUTE FUNCTION pg_temp.forbid_mapping_rebuild();
        DELETE FROM tag_domain_parents WHERE tag_domain_id = d AND child_tag_id = ids[1] AND parent_tag_id = ids[3];
        ASSERT (SELECT display_count = 2 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[3]);
        DELETE FROM tag_domain_parents WHERE tag_domain_id = d AND child_tag_id = ids[2];
        ASSERT (SELECT record_id = first_r FROM resolved_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[3]);
        ASSERT (SELECT display_count = 1 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[3]);
        ASSERT (SELECT display_count = 2 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[4]);
        DROP TRIGGER guard_rebuild ON resolved_tag_mappings;

        -- Losing C releases F in the shared program. Losing B is independent.
        -- The first record loses both, the second only B. Explicit D survives.
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        INSERT INTO tag_relationship_siblings VALUES (s, ids[3], ids[6]);
        INSERT INTO tag_relationship_set_domains VALUES (s, d);
        INSERT INTO tag_mappings VALUES (first_r, ids[6], d);
        ASSERT (SELECT NOT final_visible FROM resolved_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[6]);
        DELETE FROM tag_domain_parents WHERE tag_domain_id = d AND child_tag_id IN (ids[1], ids[5]);
        ASSERT NOT EXISTS (SELECT FROM resolved_tag_mappings WHERE tag_domain_id = d AND tag_id IN (ids[2], ids[3]));
        ASSERT NOT EXISTS (SELECT FROM tag_counts WHERE tag_domain_id = d AND tag_id IN (ids[2], ids[3]));
        ASSERT (SELECT final_visible FROM resolved_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[6]);
        ASSERT (SELECT display_count = 1 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[6]);
        ASSERT (SELECT record_id = other_r AND domain_direct AND final_visible
                FROM resolved_tag_mappings
                WHERE tag_domain_id = d
                  AND tag_id = ids[4]);
        ASSERT (SELECT display_count = 1 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[4]);
    END;
$$;

-- Downstream edits must not invoke alias DML, even with empty deltas.
CREATE FUNCTION pg_temp.forbid_alias_work() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    RAISE EXCEPTION 'Unexpected % on %',TG_OP,TG_TABLE_NAME;
END;
$$;
DO
$$
    DECLARE
        d   smallint;
        s   integer;
        ids integer[];
        r   integer;
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        INSERT INTO tag_relationship_set_domains VALUES (s, d);
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
        INSERT INTO file_info(record_id, size, extension) VALUES (r, 1, 'png');
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM
            createbatchtags(array_fill('incremental'::text, ARRAY [6]), ARRAY ['a','b','c','d','e','f']);
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]);
        INSERT INTO tag_relationship_aliases VALUES (s, ids[3], ids[4]);
        INSERT INTO tag_mappings VALUES (r, ids[1], d), (r, ids[6], d);
        CREATE TRIGGER guard_aliases
            BEFORE INSERT OR DELETE OR UPDATE
            ON program_aliases
            FOR EACH STATEMENT
        EXECUTE FUNCTION pg_temp.forbid_alias_work();
        CREATE TRIGGER guard_ideals
            BEFORE UPDATE OF ideal_id
            ON active_tag_mappings
            FOR EACH STATEMENT
        EXECUTE FUNCTION pg_temp.forbid_alias_work();
        INSERT INTO tag_domain_parents VALUES (d, ids[1], ids[3]);
        ASSERT EXISTS(SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[4]);
        INSERT INTO tag_relationship_parents VALUES (s, ids[3], ids[5]);
        ASSERT EXISTS(SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[5]);
        INSERT INTO tag_relationship_siblings VALUES (s, ids[6], ids[3]);
        ASSERT NOT EXISTS(SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ANY (ids[4:5]));
        DELETE FROM tag_relationship_siblings WHERE relationship_set_id = s;
        INSERT INTO tag_domain_siblings VALUES (d, ids[6], ids[2]);
        ASSERT (SELECT tag_id = ids[6] FROM active_tag_mappings_final WHERE tag_domain_id = d);
        DELETE FROM tag_domain_siblings WHERE tag_domain_id = d;
        DELETE FROM tag_relationship_parents WHERE relationship_set_id = s;
        DELETE FROM tag_domain_parents WHERE tag_domain_id = d;
        ASSERT (SELECT count(*) FROM active_tag_mappings_final WHERE tag_domain_id = d) = 2;
    END;
$$;
ROLLBACK;
