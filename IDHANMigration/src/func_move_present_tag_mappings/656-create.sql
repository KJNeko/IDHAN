-- A record reassignment can cross the boundary between present and offline.
-- Remove the old keys before a foreign key cascade can copy them to the
-- wrong record. Ordinary metadata edits and alias edits never run this.
BEGIN;
LOCK TABLE tag_domains, file_info, tag_mappings IN SHARE ROW EXCLUSIVE MODE;
CREATE FUNCTION move_present_tag_mappings() RETURNS TRIGGER
    LANGUAGE plpgsql AS
$$
BEGIN
    IF TG_WHEN = 'BEFORE' THEN
        IF TG_TABLE_NAME = 'file_info' THEN
            DELETE FROM present_tag_mappings WHERE record_id = OLD.record_id;
        ELSE
            DELETE
            FROM present_tag_mappings
            WHERE record_id = OLD.record_id
              AND tag_domain_id = OLD.tag_domain_id
              AND tag_id = OLD.tag_id;
        END IF;
    ELSE
        PERFORM pg_advisory_xact_lock('present_tag_mappings'::regclass::int, NEW.record_id % 1024);
        INSERT INTO present_tag_mappings
        SELECT m.record_id, m.tag_id, m.tag_domain_id
        FROM tag_mappings m
        WHERE m.record_id = NEW.record_id
        ON CONFLICT DO NOTHING;
    END IF;
    RETURN NEW;
END;
$$;
