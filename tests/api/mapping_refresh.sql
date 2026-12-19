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
ROLLBACK;
