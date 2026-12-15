CREATE TABLE tag_relationship_set_domains
(
    relationship_set_id INTEGER  NOT NULL,
    tag_domain_id       SMALLINT NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
    scope               TEXT GENERATED ALWAYS AS ('shared'::TEXT) STORED,
    FOREIGN KEY (relationship_set_id, scope)
        REFERENCES tag_relationship_sets (relationship_set_id, scope) ON DELETE CASCADE,
    PRIMARY KEY (relationship_set_id, tag_domain_id)
);
