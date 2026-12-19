-- First input to domain processing. A file_info row can exist before storage
-- completes or after deletion, so active searches still require file_is_stored.
CREATE VIEW file_tag_mappings AS
SELECT m.record_id, m.tag_id, m.tag_domain_id
FROM tag_mappings m
         JOIN file_info f USING (record_id);
