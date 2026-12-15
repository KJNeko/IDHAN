CREATE OR REPLACE TRIGGER remove_moved_tags
    BEFORE UPDATE OF record_id
    ON tag_mappings
    FOR EACH ROW
    WHEN (OLD.record_id <> NEW.record_id)
EXECUTE FUNCTION move_present_tag_mappings();
-- Transition rows also cover moves between partitions.
SELECT install_present_tag_triggers(relid)
FROM pg_partition_tree('tag_mappings');
COMMIT;
