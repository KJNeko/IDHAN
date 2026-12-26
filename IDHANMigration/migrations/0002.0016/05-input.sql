-- Mapping and file writers serialize on records, then take shared domain
-- locks before looking up canonical IDs. Read fresh snapshots after waits.
CREATE OR REPLACE FUNCTION sync_active_tag_mapping() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    edits text;
    item  record;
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
        DELETE
        FROM active_tag_mappings a USING outgoing o
        WHERE a.tag_domain_id = o.tag_domain_id
          AND a.record_id = o.record_id
          AND a.tag_id = o.tag_id;
    END IF;
    IF TG_OP <> 'DELETE' THEN
        INSERT INTO active_tag_mappings(record_id, tag_id, tag_domain_id, ideal_id)
        SELECT m.record_id, m.tag_id, m.tag_domain_id, a.ideal
        FROM incoming m
                 JOIN file_info USING (record_id)
                 JOIN domain_programs p USING (tag_domain_id)
                 LEFT JOIN program_aliases a ON a.program_id = p.local_program AND a.src = m.tag_id
        ON CONFLICT DO NOTHING;
    END IF;
    FOR item IN EXECUTE format('SELECT x.tag_domain_id,array_agg(DISTINCT x.record_id) ids
        FROM (%s) x JOIN file_info USING(record_id) GROUP BY 1 ORDER BY 1', edits)
        LOOP
            PERFORM refresh_mapping_records(item.tag_domain_id, item.ids, true, true);
        END LOOP;
    RETURN NULL;
END;
$$;

DROP TRIGGER sync_active_file_mappings ON file_info;
CREATE OR REPLACE FUNCTION sync_active_file_mappings() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    ids integer[];
    d   smallint;
BEGIN
    IF TG_OP = 'UPDATE' THEN
        SELECT array_agg(record_id)
        INTO ids
        FROM outgoing
                 FULL JOIN incoming USING (record_id)
        WHERE outgoing.record_id IS NULL
           OR incoming.record_id IS NULL;
    ELSIF TG_OP = 'INSERT' THEN
        SELECT array_agg(record_id) INTO ids FROM incoming;
    ELSE
        SELECT array_agg(record_id) INTO ids FROM outgoing;
    END IF;
    IF ids IS NULL THEN RETURN NULL; END IF;
    PERFORM 1 FROM records WHERE record_id = ANY (ids) ORDER BY record_id FOR NO KEY UPDATE;
    FOR d IN SELECT tag_domain_id
             FROM domain_programs
             WHERE tag_domain_id IN (SELECT tag_domain_id
                                     FROM tag_mappings
                                     WHERE record_id = ANY (ids))
             ORDER BY tag_domain_id FOR SHARE
        LOOP
            IF TG_OP <> 'INSERT' THEN
                DELETE FROM active_tag_mappings WHERE tag_domain_id = d AND record_id = ANY (ids);
            END IF;
            IF TG_OP <> 'DELETE' THEN
                INSERT INTO active_tag_mappings(record_id, tag_id, tag_domain_id, ideal_id)
                SELECT m.record_id, m.tag_id, d, a.ideal
                FROM tag_mappings m
                         JOIN incoming USING (record_id)
                         JOIN domain_programs p USING (tag_domain_id)
                         LEFT JOIN program_aliases a ON a.program_id = p.local_program AND a.src = m.tag_id
                WHERE m.tag_domain_id = d
                  AND m.record_id = ANY (ids)
                ON CONFLICT DO NOTHING;
            END IF;
            PERFORM refresh_mapping_records(d, ids, true, true);
        END LOOP;
    RETURN NULL;
END;
$$;
CREATE TRIGGER sync_file_insert
    AFTER INSERT
    ON file_info
    REFERENCING NEW TABLE AS incoming
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_active_file_mappings();
CREATE TRIGGER sync_file_delete
    AFTER DELETE
    ON file_info
    REFERENCING OLD TABLE AS outgoing
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_active_file_mappings();
CREATE TRIGGER sync_file_change
    AFTER UPDATE
    ON file_info
    REFERENCING OLD TABLE AS outgoing NEW TABLE AS incoming
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_active_file_mappings();
