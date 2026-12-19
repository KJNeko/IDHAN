-- Run on the disposable database. Sequence values may advance.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

DO
$$
    DECLARE
        d        smallint;
        other    smallint;
        r        integer;
        ids      integer[];
        original tid;
    BEGIN
        INSERT INTO tag_domains(domain_name, mute_tag_cycles)
        VALUES (gen_random_uuid()::text, true)
        RETURNING tag_domain_id INTO d;
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO other;
        INSERT INTO records(sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO r;
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(array_fill('domain_result'::text, ARRAY [8]), ARRAY ['a','b','c','d','e','f','g','h']);

        -- A and B independently supply C → D. E suppresses A through missing F.
        INSERT INTO tag_domain_parents VALUES (d, ids[1], ids[3]), (d, ids[2], ids[3]), (d, ids[3], ids[4]);
        INSERT INTO tag_mappings VALUES (r, ids[1], d), (r, ids[5], d), (r, ids[1], other);
        ASSERT NOT EXISTS (SELECT FROM domain_tag_mappings WHERE record_id = r);
        INSERT INTO file_info(record_id, size, extension) VALUES (r, 1, 'jpg');
        ASSERT (SELECT count(*) FROM domain_tag_mappings WHERE tag_domain_id = d AND record_id = r AND NOT suppressed) =
               4;
        SELECT ctid
        INTO STRICT original
        FROM domain_tag_mappings
        WHERE tag_domain_id = d AND record_id = r AND tag_id = ids[5];
        INSERT INTO tag_domain_siblings VALUES (d, ids[5], ids[6]), (d, ids[6], ids[1]);
        ASSERT (SELECT count(*) FROM domain_tag_mappings WHERE tag_domain_id = d AND record_id = r AND suppressed) = 3;
        ASSERT (SELECT NOT suppressed FROM domain_tag_mappings WHERE tag_domain_id = other AND record_id = r);
        EXECUTE format('INSERT INTO tag_mappings_domain_%s VALUES ($1,$2,$3)', d) USING r,ids[2],d;
        ASSERT (SELECT tag_id = ids[1]
                FROM domain_tag_mappings
                WHERE tag_domain_id = d AND record_id = r AND suppressed);
        UPDATE tag_mappings SET tag_id=ids[3] WHERE record_id = r AND tag_domain_id = d AND tag_id = ids[2];
        ASSERT (SELECT count(*) FROM domain_tag_mappings WHERE tag_domain_id = d AND record_id = r AND NOT suppressed) =
               3;

        -- Removing explicit C loses the sole visible path. An independent direct
        -- A → D does not help while A is hidden. Breaking the suppression restores it.
        DELETE FROM tag_mappings WHERE record_id = r AND tag_domain_id = d AND tag_id = ids[3];
        INSERT INTO tag_domain_parents VALUES (d, ids[1], ids[4]);
        ASSERT (SELECT suppressed
                FROM domain_tag_mappings
                WHERE tag_domain_id = d AND record_id = r AND tag_id = ids[4]);
        DELETE FROM tag_domain_siblings WHERE tag_domain_id = d AND older_id = ids[5];
        ASSERT NOT EXISTS (SELECT FROM domain_tag_mappings WHERE tag_domain_id = d AND record_id = r AND suppressed);
        INSERT INTO tag_domain_siblings VALUES (d, ids[5], ids[3]);
        ASSERT (SELECT tag_id = ids[3]
                FROM domain_tag_mappings
                WHERE tag_domain_id = d AND record_id = r AND suppressed);
        DELETE FROM tag_domain_parents WHERE tag_domain_id = d AND child_tag_id = ids[1] AND parent_tag_id = ids[4];
        ASSERT (SELECT suppressed
                FROM domain_tag_mappings
                WHERE tag_domain_id = d AND record_id = r AND tag_id = ids[4]);
        DELETE FROM tag_domain_siblings WHERE tag_domain_id = d;

        -- A cycle removes both directions. Restoring the chain also restores D.
        INSERT INTO tag_domain_parents VALUES (d, ids[4], ids[3]);
        ASSERT NOT EXISTS (SELECT FROM domain_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[4]);
        DELETE FROM tag_domain_parents WHERE tag_domain_id = d AND child_tag_id = ids[4];
        ASSERT EXISTS (SELECT FROM domain_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[4] AND NOT suppressed);
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[7]);
        ASSERT (SELECT array_agg(tag_id ORDER BY tag_id)
                FROM domain_tag_mappings
                WHERE tag_domain_id = d AND record_id = r)
            = ARRAY(SELECT unnest(ARRAY [ids[7],ids[3],ids[4],ids[5]]) ORDER BY 1);
        ASSERT (SELECT ctid = original
                FROM domain_tag_mappings
                WHERE tag_domain_id = d AND record_id = r AND tag_id = ids[5]);

        -- Inherited D suppresses E. Removing the last edge keeps E in the same table.
        INSERT INTO tag_domain_siblings VALUES (d, ids[4], ids[5]);
        ASSERT (SELECT suppressed FROM domain_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[5]);
        DELETE FROM tag_domain_siblings WHERE tag_domain_id = d;
        ASSERT (SELECT NOT suppressed FROM domain_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[5]);
        DELETE FROM file_info WHERE record_id = r;
        ASSERT NOT EXISTS (SELECT FROM domain_tag_mappings WHERE record_id = r);
        INSERT INTO file_info(record_id, size, extension) VALUES (r, 1, 'jpg');
        ASSERT (SELECT count(*) FROM domain_tag_mappings WHERE tag_domain_id = d AND record_id = r) = 4;
        DELETE FROM tag_domains WHERE tag_domain_id = d;
        ASSERT NOT EXISTS (SELECT FROM expanded_domain_rules WHERE tag_domain_id = d);
        ASSERT (SELECT tag_domain_id = other FROM domain_tag_mappings WHERE record_id = r);
    END;
$$;
ROLLBACK;
