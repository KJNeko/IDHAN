CREATE TABLE tag_relationship_siblings
(
    relationship_set_id INTEGER NOT NULL REFERENCES tag_relationship_sets ON DELETE CASCADE,
    older_id            INTEGER NOT NULL REFERENCES tags,
    younger_id          INTEGER NOT NULL REFERENCES tags,
    PRIMARY KEY (relationship_set_id, older_id, younger_id),
    CHECK (older_id <> younger_id)
);
CREATE INDEX ON tag_relationship_siblings (relationship_set_id, younger_id);
