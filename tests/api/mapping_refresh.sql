-- Use the disposable API database. Sequence values may advance.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

DO
$$
    DECLARE
        d smallint;
        r integer;
        t integer;
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
        SELECT tag_id INTO STRICT t FROM createbatchtags(ARRAY ['refresh'], ARRAY ['joint removal']);

        INSERT INTO file_info(record_id, size, extension) VALUES (r, 1, 'jpg');
        INSERT INTO tag_mappings VALUES (r, t, d);
        ASSERT EXISTS (SELECT FROM active_tag_mappings_final WHERE record_id = r AND tag_id = t);

        -- Both AFTER triggers see the file and its last mapping already gone.
        WITH removed AS (
            DELETE FROM file_info WHERE record_id = r RETURNING record_id)
        DELETE
        FROM tag_mappings USING removed
        WHERE tag_mappings.record_id = removed.record_id;

        ASSERT NOT EXISTS (SELECT FROM active_tag_mappings WHERE record_id = r);
        ASSERT NOT EXISTS (SELECT FROM resolved_tag_mappings WHERE record_id = r);
        ASSERT NOT EXISTS (SELECT FROM tag_counts WHERE tag_domain_id = d);
    END;
$$;

-- Record every proposed upsert, including conflicts. A two-pass writer
-- would touch the raw tags first and then revisit the display tags.
CREATE TEMP TABLE count_writes
(
    seq bigint GENERATED ALWAYS AS IDENTITY,
    tag integer
);
CREATE FUNCTION pg_temp.capture_count_write() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    INSERT INTO count_writes(tag) VALUES (NEW.tag_id);
    RETURN NEW;
END;
$$;
CREATE TRIGGER capture_count_write
    BEFORE INSERT
    ON tag_counts
    FOR EACH ROW
EXECUTE FUNCTION pg_temp.capture_count_write();

DO
$$
    DECLARE
        d   smallint;
        r   integer;
        ids integer[];
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
        INSERT INTO file_info(record_id, size, extension) VALUES (r, 1, 'jpg');
        SELECT array_agg(tag_id ORDER BY tag_id)
        INTO ids
        FROM createbatchtags(array_fill('mapping_order'::text, ARRAY [3]), ARRAY ['a','b','c']);
        INSERT INTO tag_domain_aliases VALUES (d, ids[3], ids[1]);
        INSERT INTO tag_domain_parents VALUES (d, ids[1], ids[2]);

        CREATE OR REPLACE FUNCTION resolve_mapping_batch(d smallint, ids integer[], local_stage boolean, new_inputs boolean)
            RETURNS SETOF display_delta
            LANGUAGE plpgsql AS
        $guard$
        BEGIN
            RAISE EXCEPTION 'Unexpected whole-record refresh';
        END;
        $guard$;

        INSERT INTO tag_mappings VALUES (r, ids[3], d), (r, ids[2], d);
        ASSERT (SELECT array_agg(tag ORDER BY seq) FROM count_writes) = ids;
        ASSERT (SELECT storage_count = 1 AND display_count = 1
                FROM tag_counts
                WHERE tag_domain_id = d
                  AND tag_id = ids[2]);

        TRUNCATE count_writes;
        DELETE FROM tag_mappings WHERE tag_domain_id = d AND record_id = r;
        ASSERT (SELECT array_agg(tag ORDER BY seq) FROM count_writes) = ids;
        ASSERT NOT EXISTS (SELECT FROM tag_counts WHERE tag_domain_id = d);

        -- The raw statement trigger still fires, but must not issue even
        -- an empty nested DELETE on the active projection.
        CREATE FUNCTION pg_temp.forbid_active_delete() RETURNS trigger
            LANGUAGE plpgsql AS
        $guard$
        BEGIN
            RAISE EXCEPTION 'Unexpected active deletion';
        END;
        $guard$;
        CREATE TRIGGER guard_empty_delete
            BEFORE DELETE
            ON active_tag_mappings
            FOR EACH STATEMENT
        EXECUTE FUNCTION pg_temp.forbid_active_delete();
        DELETE FROM tag_mappings WHERE tag_domain_id = d AND record_id = r;
    END;
$$;
ROLLBACK;
