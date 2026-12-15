-- Only copy explicit keys for records with file_info. Graph edits never write
-- these rows. Keep both access directions for record reads and reverse search.
BEGIN;
LOCK TABLE tag_domains, file_info, tag_mappings IN SHARE ROW EXCLUSIVE MODE;

CREATE TABLE present_tag_mappings AS
SELECT m.record_id, m.tag_id, m.tag_domain_id
FROM file_info f
         JOIN tag_mappings m USING (record_id);

ALTER TABLE present_tag_mappings
    ADD PRIMARY KEY (record_id, tag_domain_id, tag_id),
    ADD FOREIGN KEY (record_id) REFERENCES file_info ON DELETE CASCADE,
    ADD FOREIGN KEY (record_id, tag_id, tag_domain_id)
        REFERENCES tag_mappings ON DELETE CASCADE ON UPDATE CASCADE;
CREATE INDEX present_tag_mappings_by_tag ON present_tag_mappings (tag_id, tag_domain_id, record_id);
ANALYZE present_tag_mappings;
