-- Keep one batch per domain. UPDATE must finish both writes before resolving
-- any record, including records that moved between domains.
CREATE TYPE mapping_refresh_batch AS
(
    domain_id smallint,
    ids       integer[]
);

-- Mapping and file writers serialize on records, then take shared domain
-- locks before looking up canonical IDs. Read fresh snapshots after waits.
CREATE OR REPLACE FUNCTION sync_active_tag_mapping() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    edits   text;
    batches mapping_refresh_batch[];
    item    mapping_refresh_batch;
BEGIN
    edits := CASE TG_OP
                 WHEN 'INSERT' THEN 'TABLE incoming'
                 WHEN 'DELETE' THEN 'TABLE outgoing'
                 ELSE 'TABLE incoming UNION ALL TABLE outgoing' END;
    EXECUTE format('SELECT 1 FROM records WHERE record_id IN (SELECT record_id FROM (%s) x)
                    ORDER BY record_id FOR NO KEY UPDATE', edits);
    EXECUTE format('SELECT 1 FROM domain_programs WHERE tag_domain_id IN (SELECT tag_domain_id FROM (%s) x)
                    ORDER BY tag_domain_id FOR SHARE', edits);

    IF TG_OP <> 'INSERT' THEN
        -- The file may already be gone when both sources change in one statement.
        WITH removed AS (
            DELETE FROM active_tag_mappings a USING outgoing o
                WHERE a.tag_domain_id = o.tag_domain_id
                    AND a.record_id = o.record_id
                    AND a.tag_id = o.tag_id
                RETURNING a.tag_domain_id, a.record_id)
        SELECT array_agg((tag_domain_id, ids)::mapping_refresh_batch ORDER BY tag_domain_id)
        INTO batches
        FROM (SELECT tag_domain_id, array_agg(DISTINCT record_id) AS ids
              FROM removed
              GROUP BY tag_domain_id) grouped;
    END IF;

    IF TG_OP <> 'DELETE' THEN
        WITH added AS (
            INSERT INTO active_tag_mappings (record_id, tag_id, tag_domain_id, ideal_id)
                SELECT m.record_id, m.tag_id, m.tag_domain_id, a.ideal
                FROM incoming m
                         JOIN file_info USING (record_id)
                         JOIN domain_programs p USING (tag_domain_id)
                         LEFT JOIN program_aliases a ON a.program_id = p.local_program AND a.src = m.tag_id
                ON CONFLICT DO NOTHING
                RETURNING tag_domain_id, record_id),
             changed AS (TABLE added
                         UNION ALL
                         SELECT domain_id, unnest(ids)
                         FROM unnest(batches))
        SELECT array_agg((tag_domain_id, ids)::mapping_refresh_batch ORDER BY tag_domain_id)
        INTO batches
        FROM (SELECT tag_domain_id, array_agg(DISTINCT record_id) AS ids
              FROM changed
              GROUP BY tag_domain_id) grouped;
    END IF;

    FOREACH item IN ARRAY coalesce(batches, '{}')
        LOOP
            PERFORM refresh_mapping_records(item.domain_id, item.ids, true, true);
        END LOOP;
    RETURN NULL;
END;
$$;
