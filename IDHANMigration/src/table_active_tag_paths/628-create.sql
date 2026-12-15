-- Keep the last hop for parent provenance. Sibling suppression needs only reachability.
CREATE TABLE active_tag_paths
(
    tag_domain_id SMALLINT NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
    sibling       BOOLEAN  NOT NULL,
    source_id     INTEGER  NOT NULL,
    target_id     INTEGER  NOT NULL,
    origin_id     INTEGER  NOT NULL,
    PRIMARY KEY (tag_domain_id, source_id, sibling, target_id, origin_id)
);
CREATE INDEX ON active_tag_paths (tag_domain_id, target_id, sibling) INCLUDE (source_id);
