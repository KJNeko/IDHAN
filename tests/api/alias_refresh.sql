-- Run on a disposable database. Sequence values may advance.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path = idhan, public, ag_catalog;
SET LOCAL plpgsql.check_asserts = on;

DO
$$
    DECLARE
        d   smallint;
        s   integer;
        r   integer[];
        ids integer[];
    BEGIN
        INSERT INTO tag_domains(domain_name) VALUES (gen_random_uuid()::text) RETURNING tag_domain_id INTO d;
        INSERT INTO tag_relationship_sets(name) VALUES (gen_random_uuid()::text) RETURNING relationship_set_id INTO s;
        INSERT INTO tag_relationship_set_domains VALUES (s, d);
        WITH added AS (
            INSERT INTO records (sha256)
                SELECT sha256(uuid_send(gen_random_uuid())) FROM generate_series(1, 4)
                RETURNING record_id)
        SELECT array_agg(record_id)
        INTO r
        FROM added;
        INSERT INTO file_info(record_id, size, extension) SELECT unnest(r), 1, 'png';
        SELECT array_agg(tag_id ORDER BY subtag_text)
        INTO ids
        FROM createbatchtags(array_fill('alias_refresh'::text, ARRAY [9]),
                             ARRAY ['a','b','c','d','e','x','y','z1','z2']);

        -- X aliases A, Y aliases B. A implies C, D implies B, and B hides E in the set.
        INSERT INTO tag_domain_aliases VALUES (d, ids[6], ids[1]), (d, ids[7], ids[2]);
        INSERT INTO tag_domain_parents VALUES (d, ids[1], ids[3]), (d, ids[4], ids[2]);
        INSERT INTO tag_relationship_siblings VALUES (s, ids[2], ids[5]);
        -- An unrelated local suppression must not disable the incremental path.
        INSERT INTO tag_domain_siblings VALUES (d, ids[8], ids[9]);
        INSERT INTO tag_mappings
        VALUES (r[1], ids[6], d),
               (r[1], ids[5], d),
               (r[2], ids[2], d),
               (r[3], ids[1], d),
               (r[3], ids[4], d),
               (r[3], ids[5], d),
               (r[4], ids[1], d),
               (r[4], ids[7], d);

        -- A shared alias remaps A on the first record. The second record
        -- gains C from the same edit without crossing that shared alias.
        INSERT INTO tag_relationship_aliases VALUES (s, ids[1], ids[8]);
        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]);
        ASSERT NOT EXISTS (SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[8]);
        ASSERT (SELECT display_count = 4 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[3]);
        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d AND source_tag_id = ids[1];
        ASSERT (SELECT display_count = 3 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[8]);
        ASSERT NOT EXISTS (SELECT
                           FROM active_tag_mappings_final
                           WHERE tag_domain_id = d
                             AND record_id = r[2]
                             AND tag_id = ids[3]);
        DELETE FROM tag_relationship_aliases WHERE relationship_set_id = s;

        -- Fail even if a full refresh would produce identical final rows.
        CREATE OR REPLACE FUNCTION resolve_mapping_batch(d smallint, ids integer[], local_stage boolean, new_inputs boolean)
            RETURNS SETOF display_delta
            LANGUAGE plpgsql AS
        $guard$
        BEGIN
            RAISE EXCEPTION 'Unexpected whole-record alias refresh';
        END;
        $guard$;

        INSERT INTO tag_domain_aliases VALUES (d, ids[1], ids[2]);
        ASSERT (SELECT display_count = 4 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[3]);
        ASSERT NOT EXISTS (SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[5]);

        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d AND source_tag_id = ids[1];
        -- The chain through X changes. E becomes visible on the first record only.
        ASSERT (SELECT ideal_id = ids[1] FROM active_tag_mappings WHERE tag_domain_id = d AND tag_id = ids[6]);
        ASSERT (SELECT record_id = r[1] FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[5]);
        ASSERT (SELECT display_count = 1 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[5]);
        -- B loses its normalized parent even on a record with no edited alias.
        ASSERT (SELECT tag_id = ids[2] FROM resolved_tag_mappings WHERE tag_domain_id = d AND record_id = r[2]);
        ASSERT (SELECT display_count = 3 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[3]);
        -- B survives through D as an inherited tag and through Y as a direct tag.
        ASSERT (SELECT NOT domain_direct
                FROM resolved_tag_mappings
                WHERE tag_domain_id = d
                  AND record_id = r[3]
                  AND tag_id = ids[2]);
        ASSERT (SELECT domain_direct
                FROM resolved_tag_mappings
                WHERE tag_domain_id = d
                  AND record_id = r[4]
                  AND tag_id = ids[2]);
        ASSERT (SELECT display_count = 3 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[2]);

        UPDATE tag_domain_aliases SET target_tag_id = ids[4] WHERE tag_domain_id = d AND source_tag_id = ids[6];
        ASSERT (SELECT display_count = 2 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[3]);
        ASSERT NOT EXISTS (SELECT FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[5]);
        DELETE FROM tag_domain_aliases WHERE tag_domain_id = d;
        ASSERT (SELECT display_count = 2 FROM tag_counts WHERE tag_domain_id = d AND tag_id = ids[2]);
        ASSERT (SELECT record_id = r[1] FROM active_tag_mappings_final WHERE tag_domain_id = d AND tag_id = ids[6]);
    END;
$$;
ROLLBACK;
