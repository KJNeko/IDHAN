CREATE FUNCTION add_present_tag_mappings() RETURNS TRIGGER
    LANGUAGE plpgsql AS
$$
BEGIN
    -- Two writers can introduce the file and mappings in either order.
    -- Serialize overlapping record IDs before taking a fresh read-committed
    -- snapshot. Bound the lock count even for a large importer batch.
    PERFORM pg_advisory_xact_lock('present_tag_mappings'::regclass::int, stripe)
    FROM (SELECT DISTINCT record_id % 1024 AS stripe FROM new_rows ORDER BY stripe) stripes;

    IF TG_TABLE_NAME = 'file_info' THEN
        INSERT INTO present_tag_mappings
        SELECT m.record_id, m.tag_id, m.tag_domain_id
        FROM new_rows f
                 JOIN tag_mappings m USING (record_id)
        ON CONFLICT DO NOTHING;
    ELSE
        INSERT INTO present_tag_mappings
        SELECT m.record_id, m.tag_id, m.tag_domain_id
        FROM new_rows m
                 JOIN file_info f USING (record_id)
        ON CONFLICT DO NOTHING;
    END IF;
    RETURN NULL;
END;
$$;
