-- Canonical direct edges. Multiple raw definitions may support the same edge.
CREATE TABLE active_tag_edges
(
    tag_domain_id SMALLINT NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
    sibling       BOOLEAN  NOT NULL,
    source_id     INTEGER  NOT NULL,
    target_id     INTEGER  NOT NULL,
    PRIMARY KEY (tag_domain_id, source_id, sibling, target_id)
);
CREATE INDEX ON active_tag_edges (tag_domain_id, target_id, sibling);
