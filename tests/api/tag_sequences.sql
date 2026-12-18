-- Use the disposable test database. Rollback does not reclaim sequence values.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public;
SET LOCAL plpgsql.check_asserts = on;

DO
$$
    DECLARE
        ns           TEXT     := gen_random_uuid()::text;
        tag_seq      REGCLASS := pg_get_serial_sequence('tags', 'tag_id');
        ns_seq       REGCLASS := pg_get_serial_sequence('tag_namespaces', 'namespace_id');
        tag_before   BIGINT;
        ns_before    BIGINT;
        expected_id  INTEGER;
        returned_ids INTEGER[];
    BEGIN
        SELECT tag_id INTO STRICT expected_id FROM createbatchtags(ARRAY [ns], ARRAY ['example']);
        tag_before := currval(tag_seq);
        ns_before := currval(ns_seq);

        -- Check session-local sequence values so unrelated inserts cannot affect the test.
        FOR i IN 1..10
            LOOP
                SELECT array_agg(tag_id)
                INTO returned_ids
                FROM createbatchtags(ARRAY [ns, upper(ns), ns], ARRAY ['Example', 'EXAMPLE', 'example']);

                ASSERT returned_ids = ARRAY [expected_id, expected_id, expected_id];
            END LOOP;

        ASSERT currval(tag_seq) = tag_before, 'Repeated tags consumed tag IDs';
        ASSERT currval(ns_seq) = ns_before, 'Repeated namespaces consumed namespace IDs';
    END;
$$;
ROLLBACK;
