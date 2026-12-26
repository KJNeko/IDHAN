-- Keep explicit assignments for reimport. Only file_info rows without a
-- deletion timestamp can supply inputs to either relationship stage.
CREATE OR REPLACE FUNCTION sync_active_tag_mapping() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    edits   text;
    removed active_tag_mappings[];
    added   active_tag_mappings[];
BEGIN
    edits := CASE TG_OP
                 WHEN 'INSERT' THEN 'TABLE incoming'
                 ELSE 'TABLE outgoing' END;

    IF TG_OP = 'DELETE' THEN
        IF NOT EXISTS (TABLE outgoing) THEN RETURN NULL; END IF;
    ELSIF NOT EXISTS (TABLE incoming) THEN
        RETURN NULL;
    END IF;

    EXECUTE format('SELECT 1 FROM records WHERE record_id IN (SELECT record_id FROM (%s) x)
                    ORDER BY record_id FOR NO KEY UPDATE', edits);
    EXECUTE format('SELECT 1 FROM domain_programs WHERE tag_domain_id IN (SELECT tag_domain_id FROM (%s) x)
                    ORDER BY tag_domain_id FOR SHARE', edits);

    IF TG_OP = 'DELETE' THEN
        WITH deleted AS (
            DELETE FROM active_tag_mappings a USING outgoing o
                WHERE a.tag_domain_id = o.tag_domain_id AND a.record_id = o.record_id AND a.tag_id = o.tag_id
                RETURNING a.*)
        SELECT array_agg(x::active_tag_mappings)
        INTO removed
        FROM deleted x;
    ELSE
        WITH inserted AS (
            INSERT INTO active_tag_mappings (record_id, tag_id, tag_domain_id, ideal_id)
                SELECT m.record_id, m.tag_id, m.tag_domain_id, a.ideal
                FROM incoming m
                         JOIN file_info USING (record_id)
                         JOIN domain_programs p USING (tag_domain_id)
                         LEFT JOIN program_aliases a ON a.program_id = p.local_program AND a.src = m.tag_id
                WHERE file_info.cluster_delete_time IS NULL
                ON CONFLICT DO NOTHING RETURNING *)
        SELECT array_agg(x::active_tag_mappings)
        INTO added
        FROM inserted x;
    END IF;
    IF removed IS NOT NULL OR added IS NOT NULL THEN
        PERFORM apply_active_changes(removed, added);
    END IF;
    RETURN NULL;
END;
$$;

CREATE OR REPLACE FUNCTION sync_changed_tag_mappings() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    lost    tag_mappings[];
    gained  tag_mappings[];
    removed active_tag_mappings[];
    added   active_tag_mappings[];
BEGIN
    -- Both transition tables contain unique keys and have equal cardinality.
    SELECT array_agg(x::tag_mappings) INTO lost FROM (TABLE outgoing EXCEPT TABLE incoming) x;
    IF lost IS NULL THEN RETURN NULL; END IF;
    SELECT array_agg(x::tag_mappings) INTO gained FROM (TABLE incoming EXCEPT TABLE outgoing) x;

    PERFORM 1
    FROM records
    WHERE record_id IN (SELECT record_id FROM unnest(lost) UNION ALL SELECT record_id FROM unnest(gained))
    ORDER BY record_id FOR NO KEY UPDATE;
    PERFORM 1
    FROM domain_programs
    WHERE tag_domain_id IN (SELECT tag_domain_id FROM unnest(lost) UNION ALL SELECT tag_domain_id FROM unnest(gained))
    ORDER BY tag_domain_id FOR SHARE;

    WITH deleted AS (
        DELETE FROM active_tag_mappings a USING unnest(lost) o
            WHERE a.tag_domain_id = o.tag_domain_id AND a.record_id = o.record_id AND a.tag_id = o.tag_id
            RETURNING a.*)
    SELECT array_agg(x::active_tag_mappings)
    INTO removed
    FROM deleted x;

    WITH inserted AS (
        INSERT INTO active_tag_mappings (record_id, tag_id, tag_domain_id, ideal_id)
            SELECT m.record_id, m.tag_id, m.tag_domain_id, a.ideal
            FROM unnest(gained) m
                     JOIN file_info USING (record_id)
                     JOIN domain_programs p USING (tag_domain_id)
                     LEFT JOIN program_aliases a ON a.program_id = p.local_program AND a.src = m.tag_id
            WHERE file_info.cluster_delete_time IS NULL
            ON CONFLICT DO NOTHING RETURNING *)
    SELECT array_agg(x::active_tag_mappings)
    INTO added
    FROM inserted x;
    IF removed IS NOT NULL OR added IS NOT NULL THEN
        PERFORM apply_active_changes(removed, added);
    END IF;
    RETURN NULL;
END;
$$;

CREATE OR REPLACE FUNCTION sync_active_file_mappings() RETURNS trigger
    LANGUAGE plpgsql
AS
$$
DECLARE
    ids     bigint[];
    removed active_tag_mappings[];
    added   active_tag_mappings[];
BEGIN
    IF TG_OP = 'UPDATE' THEN
        SELECT array_agg(record_id)
        INTO ids
        FROM outgoing
                 FULL JOIN incoming USING (record_id)
        WHERE outgoing.record_id IS NULL
           OR incoming.record_id IS NULL
           OR (outgoing.cluster_delete_time IS NULL) <> (incoming.cluster_delete_time IS NULL);
    ELSIF TG_OP = 'INSERT' THEN
        SELECT array_agg(record_id) INTO ids FROM incoming WHERE cluster_delete_time IS NULL;
    ELSE
        SELECT array_agg(record_id) INTO ids FROM outgoing WHERE cluster_delete_time IS NULL;
    END IF;
    IF ids IS NULL THEN RETURN NULL; END IF;

    PERFORM 1 FROM records WHERE record_id = ANY (ids) ORDER BY record_id FOR NO KEY UPDATE;
    PERFORM 1
    FROM domain_programs
    WHERE tag_domain_id IN (SELECT tag_domain_id FROM tag_mappings WHERE record_id = ANY (ids))
    ORDER BY tag_domain_id FOR SHARE;
    -- A joint file/mapping delete may already have removed the raw rows.
    IF NOT FOUND THEN
        IF TG_OP = 'INSERT' OR NOT EXISTS (SELECT FROM active_tag_mappings WHERE record_id = ANY (ids)) THEN
            RETURN NULL;
        END IF;
    END IF;

    IF TG_OP <> 'INSERT' THEN
        WITH deleted AS (
            DELETE FROM active_tag_mappings WHERE record_id = ANY (ids) RETURNING *)
        SELECT array_agg(x::active_tag_mappings)
        INTO removed
        FROM deleted x;
    END IF;
    IF TG_OP <> 'DELETE' THEN
        WITH inserted AS (
            INSERT INTO active_tag_mappings (record_id, tag_id, tag_domain_id, ideal_id)
                SELECT m.record_id, m.tag_id, m.tag_domain_id, a.ideal
                FROM tag_mappings m
                         JOIN incoming USING (record_id)
                         JOIN domain_programs p USING (tag_domain_id)
                         LEFT JOIN program_aliases a ON a.program_id = p.local_program AND a.src = m.tag_id
                WHERE m.record_id = ANY (ids)
                  AND incoming.cluster_delete_time IS NULL
                ON CONFLICT DO NOTHING RETURNING *)
        SELECT array_agg(x::active_tag_mappings)
        INTO added
        FROM inserted x;
    END IF;
    IF removed IS NOT NULL OR added IS NOT NULL THEN
        PERFORM apply_active_changes(removed, added);
    END IF;
    RETURN NULL;
END;
$$;

-- Withdraw existing inputs in batches of whole records so aliases, parents
-- and both tag counts are updated through the same path as a new deletion.
DO
$$
    DECLARE
        ids     bigint[];
        removed active_tag_mappings[];
    BEGIN
        FOR ids IN
            SELECT array_agg(record_id)
            FROM (SELECT record_id, (row_number() OVER (ORDER BY record_id) - 1) / 1000 AS batch
                  FROM file_info
                  WHERE cluster_delete_time IS NOT NULL) deleted_files
            GROUP BY batch
            LOOP
                WITH deleted AS (
                    DELETE FROM active_tag_mappings WHERE record_id = ANY (ids) RETURNING *)
                SELECT array_agg(x::active_tag_mappings)
                INTO removed
                FROM deleted x;

                IF removed IS NOT NULL THEN
                    PERFORM apply_active_changes(removed, NULL);
                END IF;
            END LOOP;
    END;
$$;
