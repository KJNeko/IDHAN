-- Exercise writes that have no equivalent public API. Use the disposable test database.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public;
SET LOCAL plpgsql.check_asserts = on;
DO
$$
    DECLARE
        domain        SMALLINT;
        cluster       SMALLINT;
        private_set   INTEGER;
        shared_set    INTEGER;
        ids           INTEGER[];
        first_record  INTEGER;
        second_record INTEGER;
    BEGIN
        INSERT INTO tag_domains (domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO domain;
        SELECT relationship_set_id INTO STRICT private_set FROM tag_relationship_sets WHERE owner_domain_id = domain;
        INSERT INTO tag_relationship_sets (name, scope)
        VALUES (gen_random_uuid()::text, 'shared')
        RETURNING relationship_set_id INTO shared_set;
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(ARRAY ['projection','projection','projection'], ARRAY ['a','b','c']);
        INSERT INTO records (sha256)
        VALUES (sha256(uuid_send(gen_random_uuid())))
        RETURNING record_id INTO first_record;
        INSERT INTO records (sha256)
        VALUES (sha256(uuid_send(gen_random_uuid())))
        RETURNING record_id INTO second_record;

        -- Import mappings first, including a direct partition write.
        EXECUTE format('INSERT INTO tag_mappings_domain_%s VALUES ($1,$2,$3)', domain)
            USING first_record, ids[1], domain;
        ASSERT NOT EXISTS (SELECT FROM active_tag_mappings WHERE tag_domain_id = domain);
        INSERT INTO file_clusters (folder_path) VALUES (gen_random_uuid()::text) RETURNING cluster_id INTO cluster;
        INSERT INTO file_info (record_id, size, extension, cluster_id, cluster_store_time)
        VALUES (first_record, 1, 'jpg', cluster, now());
        ASSERT (SELECT tag_id FROM active_tag_mappings WHERE tag_domain_id = domain) = ids[1];

        INSERT INTO tag_relationship_aliases VALUES (private_set, ids[1], ids[2]);
        INSERT INTO tag_relationship_parents VALUES (shared_set, ids[2], ids[3]);
        ASSERT (SELECT tag_id FROM active_tag_mappings_final WHERE tag_domain_id = domain) = ids[2];
        INSERT INTO tag_relationship_set_domains (relationship_set_id, tag_domain_id) VALUES (shared_set, domain);
        ASSERT (SELECT display_count FROM tag_counts WHERE tag_domain_id = domain AND tag_id = ids[3]) = 1;
        INSERT INTO tag_relationship_parents VALUES (private_set, ids[2], ids[3]);
        DELETE FROM tag_relationship_set_domains WHERE relationship_set_id = shared_set;
        ASSERT (SELECT display_count FROM tag_counts WHERE tag_domain_id = domain AND tag_id = ids[3]) = 1;
        DELETE FROM tag_relationship_parents WHERE relationship_set_id = private_set;
        ASSERT (SELECT tag_id FROM active_tag_mappings_final WHERE tag_domain_id = domain) = ids[2];

        UPDATE tag_mappings SET record_id = second_record WHERE tag_domain_id = domain;
        ASSERT NOT EXISTS (SELECT FROM tag_counts WHERE tag_domain_id = domain);
        UPDATE file_info SET record_id = second_record WHERE record_id = first_record;
        ASSERT (SELECT record_id FROM active_tag_mappings_final WHERE tag_domain_id = domain) = second_record;
        DELETE FROM file_info WHERE record_id = second_record;
        ASSERT NOT EXISTS (SELECT FROM tag_counts WHERE tag_domain_id = domain);
        ASSERT (SELECT tag_id FROM tag_mappings WHERE tag_domain_id = domain) = ids[1];
    END;
$$;
ROLLBACK;
