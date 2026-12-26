-- Run only on the disposable API database. ALTER SEQUENCE RESTART rolls back.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

ALTER SEQUENCE records_record_id_seq RESTART WITH 4294967297;
ALTER SEQUENCE tags_tag_id_seq RESTART WITH 4294967297;

DO
$$
    DECLARE
        a      bigint;
        b      bigint;
        ids    bigint[];
        domain smallint;
        model  integer;
    BEGIN
        INSERT INTO records (sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO a;
        INSERT INTO records (sha256) VALUES (sha256(uuid_send(gen_random_uuid()))) RETURNING record_id INTO b;
        ASSERT a = 4294967297 AND b = 4294967298;
        PERFORM insert_duplicate_pair(ARRAY [a], ARRAY [b]);
        ASSERT duplicate_king(a) = b AND pair_is_ruled(a, b);
        ASSERT remove_duplicate_pair(a, b);
        ASSERT duplicate_king(a) = a;

        INSERT INTO embedding_models (model_name, model_dimensions)
        VALUES (gen_random_uuid()::text, 3)
        RETURNING model_id INTO model;
        EXECUTE format('INSERT INTO %I VALUES ($1, ''[1,2,3]'')', 'embeddings_' || model) USING a;

        INSERT INTO tag_domains (domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO domain;
        SELECT array_agg(tag_id ORDER BY tag_id)
        INTO ids
        FROM createbatchtags(ARRAY ['wide','wide'], ARRAY [gen_random_uuid()::text, gen_random_uuid()::text]);
        ASSERT ids = ARRAY [4294967297,4294967298];
        INSERT INTO file_info(record_id, size, extension) VALUES (a, 1, 'jpg');
        INSERT INTO tag_mappings VALUES (a, ids[1], domain);
        INSERT INTO tag_domain_aliases(tag_domain_id, source_tag_id, target_tag_id) VALUES (domain, ids[1], ids[2]);
        ASSERT (SELECT tag_id FROM active_tag_mappings_final WHERE record_id = a AND tag_domain_id = domain) = ids[2];
        ASSERT EXISTS (SELECT FROM tag_provenance(a) WHERE tag_id = ids[2] AND original_tag_id = ids[1]);
    END;
$$;
ROLLBACK;
