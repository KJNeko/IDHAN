-- Filter mixed mapping updates before locking records or touching either
-- projection. INSERT and DELETE retain their direct transition-table paths.
CREATE FUNCTION sync_changed_tag_mappings() RETURNS trigger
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

CREATE OR REPLACE FUNCTION attach_mapping_triggers(target regclass) RETURNS void
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('CREATE OR REPLACE TRIGGER sync_active_tag_mapping AFTER INSERT ON %s
        REFERENCING NEW TABLE AS incoming FOR EACH STATEMENT EXECUTE FUNCTION sync_active_tag_mapping()', target);
    EXECUTE format('CREATE OR REPLACE TRIGGER sync_mapping_removal AFTER DELETE ON %s
        REFERENCING OLD TABLE AS outgoing FOR EACH STATEMENT EXECUTE FUNCTION sync_active_tag_mapping()', target);
    EXECUTE format('CREATE OR REPLACE TRIGGER sync_mapping_change AFTER UPDATE ON %s
        REFERENCING OLD TABLE AS outgoing NEW TABLE AS incoming
        FOR EACH STATEMENT EXECUTE FUNCTION sync_changed_tag_mappings()', target);
END;
$$;
SELECT attach_mapping_triggers(relid)
FROM pg_partition_tree('tag_mappings');

-- An unchanged zero-count row is not a transition to zero. Filter before
-- issuing a nested DELETE, including for the empty UPDATE part of an upsert.
CREATE OR REPLACE FUNCTION prune_display_counts() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    empty_counts tag_counts[];
BEGIN
    IF NOT EXISTS (SELECT FROM changed WHERE storage_count = 0 AND display_count = 0) THEN
        RETURN NULL;
    END IF;
    SELECT array_agg(z::tag_counts)
    INTO empty_counts
    FROM (SELECT *
          FROM changed
          WHERE storage_count = 0
            AND display_count = 0
          EXCEPT
          SELECT *
          FROM previous
          WHERE storage_count = 0
            AND display_count = 0) z;
    IF empty_counts IS NULL THEN RETURN NULL; END IF;

    DELETE
    FROM tag_counts c USING unnest(empty_counts) z
    WHERE c.tag_domain_id = z.tag_domain_id
      AND c.tag_id = z.tag_id
      AND c.storage_count = 0
      AND c.display_count = 0;
    RETURN NULL;
END;
$$;

CREATE OR REPLACE TRIGGER prune_display_counts
    AFTER UPDATE
    ON tag_counts
    REFERENCING OLD TABLE AS previous NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION prune_display_counts();
