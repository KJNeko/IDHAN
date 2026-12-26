-- Use the disposable API database. Sequence values may advance.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

DO $$
DECLARE
    domain smallint;
    cluster smallint;
    a   bigint;
    b   bigint;
    ids bigint[];
    cached_row tid;
BEGIN
    INSERT INTO tag_domains (domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO domain;
    -- Check the parents, existing domains and the partitions just created by the trigger.
    ASSERT NOT EXISTS (SELECT
                       FROM unnest(ARRAY ['tag_mappings', 'active_tag_mappings', 'resolved_tag_mappings']::regclass[]) AS t
                                CROSS JOIN LATERAL pg_partition_tree(t) AS p
                                JOIN pg_attribute a ON a.attrelid = p.relid
                       WHERE a.attname IN ('record_id', 'tag_id')
                         AND a.attstattarget IS DISTINCT FROM 1000), 'unexpected mapping statistics target';

    INSERT INTO file_clusters (folder_path) VALUES (gen_random_uuid()::text) RETURNING cluster_id INTO cluster;
    INSERT INTO records (sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO a;
    INSERT INTO records (sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO b;
    SELECT array_agg(tag_id ORDER BY subtag_text) INTO ids
    FROM createbatchtags(ARRAY['active','active'], ARRAY['a','b']);

    -- Map before import, including a direct write to a newly created partition.
    EXECUTE format('INSERT INTO tag_mappings_domain_%s VALUES ($1,$2,$3)', domain) USING a, ids[1], domain;
    INSERT INTO tag_mappings VALUES (a, ids[2], domain), (a, ids[1], 1);
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings WHERE record_id = a);
    INSERT INTO file_info (record_id, size, extension, cluster_id) VALUES (a, 1, 'jpg', cluster);
    -- File metadata alone makes these inputs eligible for domain processing.
    ASSERT (SELECT count(*) FROM active_tag_mappings WHERE record_id = a) = 3;
    ASSERT (SELECT count(*) FROM active_tag_mappings WHERE record_id = a AND tag_domain_id = domain) = 2;
    SELECT ctid
    INTO STRICT cached_row
    FROM active_tag_mappings
    WHERE record_id = a
      AND tag_domain_id = domain
      AND tag_id = ids[1];
    UPDATE file_info SET cluster_store_time = now() WHERE record_id = a;
    ASSERT (SELECT count(*) FROM active_tag_mappings WHERE record_id = a) = 3;

    UPDATE file_info SET cluster_store_time = NULL WHERE record_id = a;
    ASSERT (SELECT count(*) FROM active_tag_mappings_final WHERE record_id = a) = 3;
    UPDATE file_info SET cluster_store_time = now() WHERE record_id = a;
    ASSERT (SELECT count(*) FROM active_tag_mappings WHERE record_id = a) = 3;
    UPDATE file_info SET cluster_id = NULL WHERE record_id = a;
    ASSERT (SELECT count(*) FROM active_tag_mappings_final WHERE record_id = a) = 3;
    UPDATE file_info SET cluster_id = cluster WHERE record_id = a;
    ASSERT (SELECT count(*) FROM active_tag_mappings WHERE record_id = a) = 3;
    UPDATE file_info SET cluster_delete_time = now() WHERE record_id = a;
    ASSERT (SELECT count(*) FROM active_tag_mappings WHERE record_id = a) = 3;
    UPDATE file_info SET cluster_delete_time = NULL WHERE record_id = a;
    ASSERT (SELECT count(*) FROM active_tag_mappings WHERE record_id = a) = 3;
    ASSERT (SELECT ctid = cached_row
            FROM active_tag_mappings
            WHERE record_id = a
              AND tag_domain_id = domain
              AND tag_id = ids[1]);

    -- Move the mapping, then move its file. Stored keys survive file removal.
    UPDATE tag_mappings SET record_id = b WHERE record_id = a AND tag_domain_id = domain;
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings WHERE record_id = b);
    ASSERT (SELECT tag_domain_id FROM active_tag_mappings WHERE record_id = a) = 1;
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings WHERE tag_domain_id = domain);
    UPDATE file_info SET record_id = b WHERE record_id = a;
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings WHERE record_id = a);
    ASSERT (SELECT count(*) FROM active_tag_mappings WHERE record_id = b) = 2;
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings_final WHERE record_id = a);
    ASSERT (SELECT count(*) FROM active_tag_mappings_final WHERE record_id = b) = 2;
    DELETE FROM file_info WHERE record_id = b;
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings WHERE record_id = b);
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings_final WHERE record_id = b);
    ASSERT (SELECT count(*) FROM tag_mappings WHERE record_id = b) = 2;

    -- Restoring metadata makes the assignments searchable.
    INSERT INTO file_info (record_id, size, extension) VALUES (b, 1, 'jpg');
    ASSERT (SELECT count(*) FROM active_tag_mappings WHERE record_id = b) = 2;
    EXECUTE format('DELETE FROM tag_mappings_domain_%s WHERE record_id = $1', domain) USING b;
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings WHERE record_id = b);
    EXECUTE format('INSERT INTO tag_mappings_domain_%s VALUES ($1,$2,$4), ($1,$3,$4)', domain)
        USING b, ids[1], ids[2], domain;
    ASSERT (SELECT count(*) FROM active_tag_mappings WHERE record_id = b) = 2;
    DELETE FROM file_info WHERE record_id = b;

    -- Store before mapping, then edit and delete individual keys.
    DELETE FROM tag_mappings WHERE record_id = b;
    INSERT INTO file_info (record_id, size, extension, cluster_id, cluster_store_time)
    VALUES (b, 1, 'jpg', cluster, now());
    INSERT INTO tag_mappings VALUES (b, ids[1], domain);
    INSERT INTO tag_mappings VALUES (b, ids[1], domain) ON CONFLICT DO NOTHING;
    ASSERT (SELECT tag_id FROM active_tag_mappings WHERE record_id = b) = ids[1];
    UPDATE tag_mappings SET tag_id = ids[2] WHERE record_id = b;
    ASSERT (SELECT tag_id FROM active_tag_mappings WHERE record_id = b) = ids[2];
    UPDATE tag_mappings SET tag_domain_id = 1 WHERE record_id = b;
    ASSERT (SELECT tag_id = ids[2] AND tag_domain_id = 1 FROM active_tag_mappings WHERE record_id = b);
    ASSERT (SELECT tag_domain_id FROM active_tag_mappings WHERE record_id = b) = 1;
    DELETE FROM tag_mappings WHERE record_id = b;
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings WHERE record_id = b);
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings_final WHERE record_id = b);
    INSERT INTO tag_mappings VALUES (b, ids[1], domain);
    DELETE FROM tag_domains WHERE tag_domain_id = domain;
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings WHERE record_id = b);
    ASSERT NOT EXISTS (SELECT FROM active_tag_mappings_final WHERE record_id = b);
END;
$$;
ROLLBACK;
