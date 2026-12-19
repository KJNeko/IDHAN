-- Run on the disposable database. Sequence values may advance.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

DO
$$
    DECLARE
        d         smallint;
        other     smallint;
        r         integer;
        ids       integer[];
        shared    integer;
        untouched tid;
    BEGIN
        INSERT INTO tag_domains(domain_name, mute_tag_cycles)
        VALUES (gen_random_uuid()::text, true)
        RETURNING tag_domain_id INTO d;
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO other;
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(array_fill('mapped_alias'::text, ARRAY [4]), ARRAY ['a','b','c','d']);

        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]), (d, ids[2], ids[3]);
        INSERT INTO tag_mappings VALUES (r, ids[1], d), (r, ids[1], other);
        ASSERT NOT EXISTS (SELECT FROM aliased_tag_mappings WHERE record_id = r);
        INSERT INTO file_info(record_id, size, extension) VALUES (r, 1, 'jpg');
        EXECUTE format('INSERT INTO tag_mappings_domain_%s VALUES ($1,$2,$4),($1,$3,$4)', d)
            USING r,ids[2],ids[3],d;
        ASSERT (SELECT count(*) FROM file_tag_mappings WHERE record_id = r AND ideal_id = ids[3]) = 2;
        ASSERT (SELECT tag_id = ids[3] FROM aliased_tag_mappings WHERE record_id = r AND tag_domain_id = d);
        ASSERT (SELECT tag_id = ids[1] FROM aliased_tag_mappings WHERE record_id = r AND tag_domain_id = other);
        SELECT ctid
        INTO STRICT untouched
        FROM file_tag_mappings
        WHERE record_id = r
          AND tag_domain_id = d
          AND tag_id = ids[3]
          AND ideal_id IS NULL;

        -- A set cannot rewrite domain input. Redirecting B moves A and B, leaving explicit C.
        INSERT INTO tag_relationship_sets(name)
        VALUES (gen_random_uuid()::text)
        RETURNING relationship_set_id INTO shared;
        INSERT INTO tag_relationship_aliases VALUES (shared, ids[3], ids[4]);
        INSERT INTO tag_relationship_set_domains VALUES (shared, d);
        ASSERT (SELECT tag_id = ids[3] FROM aliased_tag_mappings WHERE record_id = r AND tag_domain_id = d);
        UPDATE tag_domain_aliases SET target_tag_id=ids[4] WHERE tag_domain_id = d AND source_tag_id = ids[2];
        ASSERT (SELECT count(*) FROM file_tag_mappings WHERE record_id = r AND ideal_id = ids[4]) = 2;
        ASSERT (SELECT ctid = untouched
                FROM file_tag_mappings
                WHERE record_id = r AND tag_domain_id = d AND tag_id = ids[3]);
        ASSERT (SELECT count(*) FROM aliased_tag_mappings WHERE record_id = r AND tag_domain_id = d) = 2;

        INSERT INTO tag_domain_aliases VALUES (d, ids[4], ids[2]);
        ASSERT (SELECT ideal_id = ids[2]
                FROM file_tag_mappings
                WHERE record_id = r AND tag_domain_id = d AND tag_id = ids[1]);
        ASSERT (SELECT ideal_id IS NULL
                FROM file_tag_mappings
                WHERE record_id = r AND tag_domain_id = d AND tag_id = ids[2]);
        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d AND source_tag_id = ids[4];
        DELETE FROM tag_mappings WHERE record_id = r AND tag_domain_id = d AND tag_id = ids[2];
        ASSERT EXISTS (SELECT FROM aliased_tag_mappings WHERE record_id = r AND tag_domain_id = d AND tag_id = ids[4]);
        DELETE FROM file_info WHERE record_id = r;
        ASSERT NOT EXISTS (SELECT FROM aliased_tag_mappings WHERE record_id = r);
        INSERT INTO file_info(record_id, size, extension) VALUES (r, 1, 'jpg');
        ASSERT (SELECT ideal_id = ids[4]
                FROM file_tag_mappings
                WHERE record_id = r AND tag_domain_id = d AND tag_id = ids[1]);
        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d;
        ASSERT NOT EXISTS (SELECT FROM file_tag_mappings WHERE record_id = r AND ideal_id IS NOT NULL);
        DELETE FROM tag_domains WHERE tag_domain_id = d;
        ASSERT (SELECT tag_domain_id = other FROM aliased_tag_mappings WHERE record_id = r);
    END;
$$;
ROLLBACK;
