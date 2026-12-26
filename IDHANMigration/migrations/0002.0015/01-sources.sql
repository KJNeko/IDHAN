-- The second pass is keyed by domain, since each domain can select a
-- different combination of sets. Never feed local rules into this merge.
LOCK TABLE tag_domains, tag_relationship_sets, tag_relationship_set_domains,
    tag_relationship_aliases, tag_relationship_parents, tag_relationship_siblings,
    domain_tag_mappings IN SHARE ROW EXCLUSIVE MODE;

CREATE VIEW set_alias_sources AS
SELECT DISTINCT tag_domain_id, source_tag_id, target_tag_id
FROM tag_relationship_set_domains
         JOIN tag_relationship_aliases USING (relationship_set_id);

CREATE VIEW set_rule_sources AS
SELECT tag_domain_id, 'parent'::text AS kind, child_tag_id AS src, parent_tag_id AS dst
FROM tag_relationship_set_domains
         JOIN tag_relationship_parents USING (relationship_set_id)
UNION
SELECT tag_domain_id, 'suppression', older_id, younger_id
FROM tag_relationship_set_domains
         JOIN tag_relationship_siblings USING (relationship_set_id);

-- A duplicate rule may be supported by multiple sets. Distinct targets
-- for the same alias must fail the merge, including during backfill.
CREATE TABLE merged_set_aliases
(
    tag_domain_id smallint REFERENCES tag_domains ON DELETE CASCADE,
    source_tag_id integer NOT NULL,
    target_tag_id integer NOT NULL,
    PRIMARY KEY (tag_domain_id, source_tag_id)
);
CREATE INDEX ON merged_set_aliases (tag_domain_id, target_tag_id);

CREATE TABLE flattened_set_aliases
(
    tag_domain_id smallint REFERENCES tag_domains ON DELETE CASCADE,
    source_tag_id integer NOT NULL,
    ideal_id      integer NOT NULL,
    PRIMARY KEY (tag_domain_id, source_tag_id),
    CHECK (source_tag_id <> ideal_id)
);
CREATE INDEX ON flattened_set_aliases (tag_domain_id, ideal_id);
