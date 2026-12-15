CREATE TABLE tag_relationship_aliases
(
    relationship_set_id INTEGER NOT NULL REFERENCES tag_relationship_sets ON DELETE CASCADE,
    source_tag_id       INTEGER NOT NULL REFERENCES tags,
    target_tag_id       INTEGER NOT NULL REFERENCES tags,
    PRIMARY KEY (relationship_set_id, source_tag_id),
    CHECK (source_tag_id <> target_tag_id)
);
CREATE INDEX ON tag_relationship_aliases (relationship_set_id, target_tag_id);

INSERT INTO tag_relationship_aliases (relationship_set_id, source_tag_id, target_tag_id)
SELECT s.relationship_set_id, a.aliased_id, a.alias_id
FROM tag_aliases a
         JOIN tag_relationship_sets s ON s.owner_domain_id = a.tag_domain_id;
