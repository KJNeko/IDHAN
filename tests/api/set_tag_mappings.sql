-- Run against the disposable API database. Sequences may advance.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan,public,ag_catalog;
SET LOCAL plpgsql.check_asserts = on;
DO
$$
    DECLARE
        d        smallint;
        other    smallint;
        r        integer;
        s        integer;
        t        integer;
        ids      integer[];
        original tid;
    BEGIN
        INSERT INTO tag_domains(domain_name, mute_tag_cycles)
        VALUES (gen_random_uuid()::text, true)
        RETURNING tag_domain_id INTO d;
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO other;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO t;
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(array_fill('set_result'::text, ARRAY [9]), ARRAY ['a','b','c','d','e','f','g','h','i']);

        -- Domain A → B adds C. The set pass must see C but never A.
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]);
        INSERT INTO tag_domain_parents VALUES (d, ids[2], ids[3]);
        INSERT INTO file_info(record_id, size, extension) VALUES (r, 1, 'jpg');
        INSERT INTO tag_mappings VALUES (r, ids[1], d), (r, ids[8], d), (r, ids[3], other);
        ASSERT (SELECT count(*) FROM set_tag_mappings WHERE record_id = r AND NOT suppressed) = 4;
        SELECT ctid
        INTO STRICT original
        FROM domain_tag_mappings
        WHERE tag_domain_id = d AND record_id = r AND tag_id = ids[3];
        INSERT INTO tag_relationship_aliases VALUES (s, ids[3], ids[4]), (t, ids[4], ids[5]);
        INSERT INTO tag_relationship_parents VALUES (s, ids[1], ids[9]), (s, ids[3], ids[6]), (t, ids[6], ids[7]);
        INSERT INTO tag_relationship_siblings VALUES (s, ids[7], ids[9]), (t, ids[9], ids[8]);
        INSERT INTO tag_relationship_set_domains VALUES (s, d), (t, d);
        ASSERT (SELECT ideal_id FROM flattened_set_aliases WHERE tag_domain_id = d AND source_tag_id = ids[3]) = ids[5];
        ASSERT
            (SELECT array_agg(tag_id ORDER BY tag_id) FROM set_tag_mappings WHERE tag_domain_id = d AND NOT suppressed)
                = ARRAY(SELECT unnest(ARRAY [ids[2],ids[5],ids[6],ids[7]]) ORDER BY 1);
        ASSERT (SELECT tag_id = ids[8] FROM set_tag_mappings WHERE tag_domain_id = d AND suppressed);
        ASSERT (SELECT ctid = original
                FROM domain_tag_mappings
                WHERE tag_domain_id = d AND record_id = r AND tag_id = ids[3]);
        ASSERT (SELECT tag_id = ids[3] FROM set_tag_mappings WHERE tag_domain_id = other);

        -- Domain flag updates remove and restore a whole branch downstream.
        INSERT INTO tag_domain_siblings VALUES (d, ids[8], ids[3]);
        ASSERT (SELECT count(*) FROM set_tag_mappings WHERE tag_domain_id = d) = 2;
        ASSERT NOT EXISTS (SELECT FROM set_tag_mappings WHERE tag_domain_id = d AND suppressed);
        DELETE FROM tag_domain_siblings WHERE tag_domain_id = d;
        ASSERT (SELECT count(*) FROM set_tag_mappings WHERE tag_domain_id = d) = 5;

        -- Independent support survives suppression of a set child.
        INSERT INTO tag_relationship_siblings VALUES (s, ids[2], ids[6]);
        ASSERT (SELECT count(*) FROM set_tag_mappings WHERE tag_domain_id = d AND suppressed) = 2;
        INSERT INTO tag_mappings VALUES (r, ids[7], d);
        ASSERT (SELECT NOT suppressed FROM set_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[7]);
        DELETE FROM tag_mappings WHERE record_id = r AND tag_id = ids[7];
        DELETE FROM tag_relationship_siblings WHERE relationship_set_id = s AND older_id = ids[2];

        -- Duplicate support across sets, alias retargeting and cycle restoration.
        INSERT INTO tag_relationship_aliases VALUES (t, ids[3], ids[4]);
        INSERT INTO tag_relationship_parents VALUES (t, ids[3], ids[6]);
        DELETE FROM tag_relationship_aliases WHERE relationship_set_id = s;
        DELETE FROM tag_relationship_parents WHERE relationship_set_id = s AND child_tag_id = ids[3];
        ASSERT (SELECT count(*) FROM set_tag_mappings WHERE tag_domain_id = d) = 5;
        UPDATE tag_relationship_aliases
        SET target_tag_id=ids[3]
        WHERE relationship_set_id = t AND source_tag_id = ids[4];
        ASSERT NOT EXISTS (SELECT FROM flattened_set_aliases WHERE tag_domain_id = d);
        ASSERT EXISTS (SELECT FROM set_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[3]);
        DELETE FROM tag_relationship_aliases WHERE relationship_set_id = t AND source_tag_id = ids[4];
        ASSERT EXISTS (SELECT FROM set_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[4]);
        INSERT INTO tag_relationship_parents VALUES (s, ids[7], ids[6]);
        ASSERT (SELECT count(*) FROM muted_set_edges WHERE tag_domain_id = d) = 2;
        ASSERT NOT EXISTS (SELECT FROM set_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[7]);
        DELETE FROM tag_relationship_parents WHERE relationship_set_id = s AND child_tag_id = ids[7];
        ASSERT EXISTS (SELECT FROM set_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[7]);

        UPDATE tag_relationship_set_domains SET tag_domain_id=other WHERE relationship_set_id = t;
        ASSERT (SELECT count(*) FROM set_tag_mappings WHERE tag_domain_id = other) = 3;
        ASSERT EXISTS (SELECT FROM set_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[3]);
        DELETE FROM tag_relationship_sets WHERE relationship_set_id = t;
        ASSERT (SELECT tag_id = ids[3] FROM set_tag_mappings WHERE tag_domain_id = other);

        -- A suppression-only set must ignore a hidden domain blocker, even
        -- when a later mapping edit causes a full record refresh.
        DELETE FROM tag_relationship_parents WHERE relationship_set_id = s;
        INSERT INTO tag_relationship_siblings VALUES (s, ids[3], ids[8]);
        ASSERT (SELECT suppressed FROM set_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[8]);
        INSERT INTO tag_domain_siblings VALUES (d, ids[2], ids[3]);
        INSERT INTO tag_mappings VALUES (r, ids[6], d);
        ASSERT (SELECT NOT suppressed FROM set_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[8]);
        DELETE FROM tag_domain_siblings WHERE tag_domain_id = d;
        ASSERT (SELECT suppressed FROM set_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[8]);
        DELETE FROM tag_relationship_set_domains WHERE tag_domain_id = d;
        ASSERT (SELECT count(*) FROM set_tag_mappings WHERE tag_domain_id = d AND NOT suppressed) = 4;
        DELETE FROM file_info WHERE record_id = r;
        ASSERT NOT EXISTS (SELECT FROM set_tag_mappings WHERE record_id = r);
        DELETE FROM tag_domains WHERE tag_domain_id = d;
        ASSERT NOT EXISTS (SELECT FROM expanded_set_rules WHERE tag_domain_id = d);
    END;
$$;
ROLLBACK;
