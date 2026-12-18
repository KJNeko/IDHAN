-- Block source writes until the backfill and triggers are visible together.
LOCK TABLE tag_domains, tag_mappings, file_info IN SHARE ROW EXCLUSIVE MODE;

CREATE FUNCTION file_is_stored(info file_info) RETURNS boolean
    LANGUAGE sql IMMUTABLE PARALLEL SAFE
    RETURN info.cluster_id IS NOT NULL
       AND info.cluster_store_time IS NOT NULL
       AND info.cluster_delete_time IS NULL;

CREATE TABLE active_tag_mappings AS
SELECT m.record_id, m.tag_id, m.tag_domain_id
FROM tag_mappings m
JOIN file_info f USING (record_id)
WHERE file_is_stored(f);

ALTER TABLE active_tag_mappings ADD PRIMARY KEY (record_id, tag_domain_id, tag_id);
CREATE INDEX active_tag_mappings_by_tag ON active_tag_mappings (tag_id, tag_domain_id, record_id);
ANALYZE active_tag_mappings;

-- Both writers lock the same stable record before reading the other source.
-- A separate statement after the lock sees concurrent commits at READ COMMITTED.
CREATE FUNCTION sync_active_tag_mapping() RETURNS trigger
    LANGUAGE plpgsql AS $$
BEGIN
    PERFORM 1 FROM records
    WHERE record_id IN (OLD.record_id, NEW.record_id)
    ORDER BY record_id FOR NO KEY UPDATE;

    IF TG_OP <> 'INSERT' THEN
        DELETE FROM active_tag_mappings
        WHERE record_id = OLD.record_id AND tag_domain_id = OLD.tag_domain_id AND tag_id = OLD.tag_id;
    END IF;

    IF TG_OP <> 'DELETE' THEN
        INSERT INTO active_tag_mappings (record_id, tag_id, tag_domain_id)
        SELECT NEW.record_id, NEW.tag_id, NEW.tag_domain_id
        FROM file_info f
        WHERE f.record_id = NEW.record_id AND file_is_stored(f)
        ON CONFLICT DO NOTHING;
    END IF;
    RETURN NULL;
END;
$$;

-- Row triggers also cover direct writes to current and future domain partitions.
CREATE TRIGGER sync_active_tag_mapping
    AFTER INSERT OR UPDATE OR DELETE ON tag_mappings
    FOR EACH ROW EXECUTE FUNCTION sync_active_tag_mapping();

CREATE FUNCTION sync_active_file_mappings() RETURNS trigger
    LANGUAGE plpgsql AS $$
BEGIN
    IF OLD.record_id = NEW.record_id AND file_is_stored(OLD) = file_is_stored(NEW) THEN
        RETURN NULL;
    END IF;

    PERFORM 1 FROM records
    WHERE record_id IN (OLD.record_id, NEW.record_id)
    ORDER BY record_id FOR NO KEY UPDATE;

    IF TG_OP <> 'INSERT' AND file_is_stored(OLD) THEN
        DELETE FROM active_tag_mappings WHERE record_id = OLD.record_id;
    END IF;

    IF TG_OP <> 'DELETE' AND file_is_stored(NEW) THEN
        INSERT INTO active_tag_mappings (record_id, tag_id, tag_domain_id)
        SELECT record_id, tag_id, tag_domain_id
        FROM tag_mappings
        WHERE record_id = NEW.record_id
        ON CONFLICT DO NOTHING;
    END IF;
    RETURN NULL;
END;
$$;

CREATE TRIGGER sync_active_file_mappings
    AFTER INSERT OR DELETE OR UPDATE OF record_id, cluster_id, cluster_store_time, cluster_delete_time ON file_info
    FOR EACH ROW EXECUTE FUNCTION sync_active_file_mappings();
