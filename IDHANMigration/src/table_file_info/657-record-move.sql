CREATE TRIGGER remove_moved_tags
    BEFORE UPDATE OF record_id
    ON file_info
    FOR EACH ROW
    WHEN (OLD.record_id <> NEW.record_id)
EXECUTE FUNCTION move_present_tag_mappings();
CREATE TRIGGER add_moved_tags
    AFTER UPDATE OF record_id
    ON file_info
    FOR EACH ROW
    WHEN (OLD.record_id <> NEW.record_id)
EXECUTE FUNCTION move_present_tag_mappings();
