-- Preserve the original identity for stored searches and for undoing aliases.
ALTER TABLE active_tag_mappings
    ADD COLUMN ideal_id integer
        CHECK (ideal_id IS NULL OR ideal_id <> tag_id);

UPDATE active_tag_mappings m
SET ideal_id=a.target_tag_id
FROM effective_tag_aliases a
WHERE a.tag_domain_id = m.tag_domain_id
  AND a.source_tag_id = m.tag_id;

CREATE INDEX active_tag_mappings_by_ideal ON active_tag_mappings (tag_domain_id, ideal_id, record_id)
    WHERE ideal_id IS NOT NULL;
ANALYZE active_tag_mappings;
