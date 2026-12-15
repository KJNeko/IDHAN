CREATE TABLE tag_relationship_parents
(
    relationship_set_id INTEGER NOT NULL REFERENCES tag_relationship_sets ON DELETE CASCADE,
    child_tag_id        INTEGER NOT NULL REFERENCES tags,
    parent_tag_id       INTEGER NOT NULL REFERENCES tags,
    PRIMARY KEY (relationship_set_id, child_tag_id, parent_tag_id),
    CHECK (child_tag_id <> parent_tag_id)
);
CREATE INDEX ON tag_relationship_parents (relationship_set_id, parent_tag_id);

INSERT INTO tag_relationship_parents (relationship_set_id, child_tag_id, parent_tag_id)
SELECT s.relationship_set_id, p.child_id, p.parent_id
FROM tag_parents p
         JOIN tag_relationship_sets s ON s.owner_domain_id = p.tag_domain_id;
