-- Each domain partition already has a record-first primary key.
CREATE INDEX IF NOT EXISTS tag_mappings_by_tag ON tag_mappings (tag_id, record_id) INCLUDE (tag_domain_id);
