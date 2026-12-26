-- Both active writers now collect the rows they actually changed. Updating
-- storage counts from a nested trigger would lock them before display counts.
DROP TRIGGER stored_count_inserts ON active_tag_mappings;
DROP TRIGGER stored_count_deletes ON active_tag_mappings;

CREATE FUNCTION apply_active_changes(removed active_tag_mappings[], added active_tag_mappings[]) RETURNS void
    LANGUAGE plpgsql
    SET jit = off AS
$$
BEGIN
    -- Resolve both halves of a move against the final inputs. Each domain
    -- gets only changed canonical tags, including aliases of deleted tags.
    WITH changes AS MATERIALIZED (SELECT tag_domain_id,
                                         tag_id,
                                         -1                                                          AS n,
                                         (record_id, coalesce(ideal_id, tag_id), NULL)::input_change AS edit
                                  FROM unnest(removed)
                                  UNION ALL
                                  SELECT tag_domain_id, tag_id, 1, (record_id, NULL, coalesce(ideal_id, tag_id))::input_change
                                  FROM unnest(added)),
         domains AS (SELECT tag_domain_id, array_agg(edit) AS inputs FROM changes GROUP BY tag_domain_id),
         totals AS (SELECT c.tag_domain_id, c.tag_id, sum(c.n) AS stored, 0::bigint AS visible
                    FROM changes c
                             JOIN domain_programs USING (tag_domain_id)
                    GROUP BY c.tag_domain_id, c.tag_id
                    UNION ALL
                    SELECT d.tag_domain_id, x.tag_id, 0, x.n
                    FROM domains d
                             JOIN domain_programs p USING (tag_domain_id)
                             CROSS JOIN LATERAL resolve_input_changes(d.tag_domain_id, p.local_program, p.set_program,
                                                                      d.inputs, NULL) x)
    INSERT
    INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
    SELECT tag_domain_id, tag_id, sum(stored), sum(visible)
    FROM totals
    GROUP BY tag_domain_id, tag_id
    HAVING sum(stored) <> 0
        OR sum(visible) <> 0
    ORDER BY tag_id, tag_domain_id
    ON CONFLICT (tag_id, tag_domain_id) DO UPDATE
        SET storage_count = tag_counts.storage_count + excluded.storage_count,
            display_count = tag_counts.display_count + excluded.display_count;
END;
$$;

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
                 WHEN 'DELETE' THEN 'TABLE outgoing'
                 ELSE 'TABLE incoming UNION ALL TABLE outgoing' END;

    -- UPDATE has equally many old and new rows, each with unique keys.
    -- Comparing sets also handles changes in transition table order.
    IF TG_OP = 'DELETE' THEN
        IF NOT EXISTS (TABLE outgoing) THEN RETURN NULL; END IF;
    ELSIF TG_OP = 'UPDATE' THEN
        IF NOT EXISTS (TABLE incoming EXCEPT TABLE outgoing) THEN RETURN NULL; END IF;
    ELSIF NOT EXISTS (TABLE incoming) THEN
        RETURN NULL;
    END IF;

    EXECUTE format('SELECT 1 FROM records WHERE record_id IN (SELECT record_id FROM (%s) x)
                    ORDER BY record_id FOR NO KEY UPDATE', edits);
    EXECUTE format('SELECT 1 FROM domain_programs WHERE tag_domain_id IN (SELECT tag_domain_id FROM (%s) x)
                    ORDER BY tag_domain_id FOR SHARE', edits);

    IF TG_OP <> 'INSERT' THEN
        WITH deleted AS (
            DELETE FROM active_tag_mappings a USING outgoing o
                WHERE a.tag_domain_id = o.tag_domain_id AND a.record_id = o.record_id AND a.tag_id = o.tag_id
                RETURNING a.*)
        SELECT array_agg(x::active_tag_mappings)
        INTO removed
        FROM deleted x;
    END IF;
    IF TG_OP <> 'DELETE' THEN
        WITH inserted AS (
            INSERT INTO active_tag_mappings (record_id, tag_id, tag_domain_id, ideal_id)
                SELECT m.record_id, m.tag_id, m.tag_domain_id, a.ideal
                FROM incoming m
                         JOIN file_info USING (record_id)
                         JOIN domain_programs p USING (tag_domain_id)
                         LEFT JOIN program_aliases a ON a.program_id = p.local_program AND a.src = m.tag_id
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

CREATE OR REPLACE FUNCTION sync_active_file_mappings() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    ids     integer[];
    removed active_tag_mappings[];
    added   active_tag_mappings[];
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
