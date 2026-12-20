-- Run on a disposable database. Fail on nested statements even if they affect no rows.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

CREATE FUNCTION pg_temp.unexpected_write() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    RAISE EXCEPTION 'Unexpected % on %', TG_OP, TG_TABLE_NAME;
END;
$$;

DO
$$
    DECLARE
        d               smallint;
        s               integer;
        r               integer;
        empty_record    integer;
        ids             integer[];
        revision_before bigint;
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        INSERT INTO tag_relationship_set_domains VALUES (s, d);
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO empty_record;
        SELECT array_agg(tag_id ORDER BY tag_id)
        INTO ids
        FROM createbatchtags(array_fill('guard'::text, ARRAY [4]), ARRAY ['a','b','c','d']);
        INSERT INTO file_info(record_id, size, extension) VALUES (r, 1, 'jpg');
        INSERT INTO tag_mappings VALUES (r, ids[1], d);
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]);
        SELECT revision INTO STRICT revision_before FROM tag_graphs WHERE tag_domain_id = d;

        CREATE TRIGGER guard_active
            BEFORE INSERT OR UPDATE OR DELETE
            ON active_tag_mappings
            FOR EACH STATEMENT
        EXECUTE FUNCTION pg_temp.unexpected_write();
        CREATE TRIGGER guard_cleanup
            BEFORE DELETE
            ON tag_programs
            FOR EACH STATEMENT
        EXECUTE FUNCTION pg_temp.unexpected_write();
        CREATE TRIGGER guard_muted
            BEFORE DELETE
            ON muted_ptr_rules
            FOR EACH STATEMENT
        EXECUTE FUNCTION pg_temp.unexpected_write();
        CREATE TRIGGER guard_prune
            BEFORE DELETE
            ON tag_counts
            FOR EACH STATEMENT
        EXECUTE FUNCTION pg_temp.unexpected_write();

        INSERT INTO tag_mappings VALUES (r, ids[1], d) ON CONFLICT DO NOTHING;
        UPDATE tag_mappings SET tag_id = tag_id WHERE record_id = r AND tag_domain_id = d;
        DELETE FROM tag_mappings WHERE record_id = r AND tag_domain_id = d AND tag_id = ids[3];
        UPDATE file_info SET size = size + 1 WHERE record_id = r;
        INSERT INTO file_info(record_id, size, extension) VALUES (empty_record, 1, 'jpg');
        DELETE FROM file_info WHERE record_id = empty_record;
        INSERT INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count) VALUES (d, ids[4], 0, 0);
        UPDATE tag_counts SET storage_count = storage_count WHERE tag_domain_id = d;
        UPDATE tag_counts SET display_count = 0 WHERE false;
        DELETE FROM tag_domain_parents WHERE tag_domain_id = d;
        UPDATE tag_domain_aliases SET target_tag_id = target_tag_id WHERE tag_domain_id = d;
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]) ON CONFLICT DO NOTHING;
        UPDATE tag_relationship_set_domains SET tag_domain_id = d WHERE relationship_set_id = s;
        DELETE FROM tag_relationship_set_domains WHERE false;
        ASSERT (SELECT revision FROM tag_graphs WHERE tag_domain_id = d) = revision_before;

        DROP TRIGGER guard_active ON active_tag_mappings;
        DROP TRIGGER guard_muted ON muted_ptr_rules;
        CREATE TRIGGER guard_counts
            BEFORE INSERT OR UPDATE
            ON tag_counts
            FOR EACH STATEMENT
        EXECUTE FUNCTION pg_temp.unexpected_write();
        -- Real rule changes without any matching inputs must stop before counts.
        INSERT INTO tag_domain_aliases VALUES (d, ids[3], ids[4]);
        ASSERT (SELECT revision FROM tag_graphs WHERE tag_domain_id = d) = revision_before + 1;

        CREATE OR REPLACE FUNCTION refresh_mapping_records(d smallint, ids integer[], local_stage boolean, new_inputs boolean)
            RETURNS void
            LANGUAGE plpgsql AS
        $guard$
        BEGIN
            RAISE EXCEPTION 'Unexpected record refresh';
        END;
        $guard$;
        INSERT INTO tag_domain_parents VALUES (d, ids[4], ids[1]);
    END;
$$;
ROLLBACK;
