CREATE INDEX resolved_visible_by_record
    ON resolved_tag_mappings (record_id, tag_domain_id)
    INCLUDE (tag_id)
    WHERE final_visible;
