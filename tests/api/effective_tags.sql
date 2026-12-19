-- Both stages publish synchronously. The database should reject an entire
-- bad merge even when no record currently uses the conflicting tags.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan,public,ag_catalog;
SET LOCAL plpgsql.check_asserts = on;
DO
$$
    DECLARE
        d        smallint;
        other    smallint;
        s        integer;
        t        integer;
        r        integer;
        ids      integer[];
        program  integer;
        baseline tid;
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO other;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO t;
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
        INSERT INTO file_info(record_id, size, extension) VALUES (r, 100, 'jpg');
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(array_fill('effective'::text, ARRAY [8]), ARRAY ['a','b','c','d','e','f','g','h']);
        INSERT INTO tag_mappings VALUES (r, ids[1], d), (r, ids[7], d), (r, ids[2], other);
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]);
        INSERT INTO tag_domain_parents VALUES (d, ids[2], ids[3]);
        INSERT INTO tag_relationship_aliases VALUES (s, ids[2], ids[1]), (t, ids[1], ids[2]);
        INSERT INTO tag_relationship_set_domains VALUES (s, d);
        ASSERT EXISTS(SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[1]);
        BEGIN
            INSERT INTO tag_relationship_set_domains VALUES (t, d);
            RAISE EXCEPTION 'Accepted opposite set aliases';
        EXCEPTION
            WHEN raise_exception THEN
                IF SQLERRM NOT LIKE 'Cycle detected%domain %' THEN RAISE; END IF;
        END;
        ASSERT NOT EXISTS(SELECT FROM tag_relationship_set_domains WHERE tag_domain_id = d AND relationship_set_id = t);
        UPDATE tag_relationship_aliases SET source_tag_id=ids[2], target_tag_id=ids[4] WHERE relationship_set_id = t;
        BEGIN
            INSERT INTO tag_relationship_set_domains VALUES (t, d);
            RAISE EXCEPTION 'Accepted competing targets';
        EXCEPTION
            WHEN raise_exception THEN
                IF SQLERRM NOT LIKE 'Conflicting alias targets%' THEN RAISE; END IF;
        END;
        DELETE FROM tag_relationship_aliases WHERE relationship_set_id = t;
        INSERT INTO tag_relationship_set_domains VALUES (t, d), (t, other), (s, other);
        SELECT set_program INTO STRICT program FROM domain_programs WHERE tag_domain_id = d;
        ASSERT (SELECT set_program = program FROM domain_programs WHERE tag_domain_id = other);

        -- A set suppressing the domain child must leave its domain parent.
        INSERT INTO tag_relationship_siblings VALUES (t, ids[7], ids[1]);
        ASSERT NOT EXISTS(SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[1]);
        ASSERT EXISTS(SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[3]);
        ASSERT EXISTS(SELECT FROM active_tag_mappings_final WHERE tag_domain_id = other AND tag_id = ids[1]);
        SELECT ctid INTO STRICT baseline FROM program_aliases WHERE program_id = program;
        INSERT INTO tag_relationship_parents VALUES (t, ids[3], ids[5]), (s, ids[5], ids[6]);
        ASSERT (SELECT ctid = baseline FROM program_aliases WHERE program_id = program);
        ASSERT EXISTS(SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[6]);
        BEGIN
            INSERT INTO tag_relationship_siblings VALUES (s, ids[6], ids[3]);
            RAISE EXCEPTION 'Accepted a mixed set cycle';
        EXCEPTION
            WHEN raise_exception THEN
                IF SQLERRM NOT LIKE 'Cycle detected%' THEN RAISE; END IF;
    END;
        ASSERT NOT EXISTS(SELECT FROM tag_relationship_siblings WHERE relationship_set_id = s);
        ASSERT (SELECT count(*) FROM active_tag_mappings_final WHERE tag_domain_id = d) = 4;

        -- Removing one support does not remove a rule still held by the other set.
        INSERT INTO tag_relationship_parents VALUES (s, ids[3], ids[5]);
        DELETE FROM tag_relationship_parents WHERE relationship_set_id = t;
        ASSERT EXISTS(SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[6]);
        DELETE FROM tag_relationship_sets WHERE relationship_set_id = s;
        ASSERT NOT EXISTS(SELECT FROM program_paths WHERE program_id = program);
        ASSERT (SELECT count(*) FROM active_tag_mappings_final WHERE tag_domain_id = d) = 3;
    END;
$$;
ROLLBACK;
