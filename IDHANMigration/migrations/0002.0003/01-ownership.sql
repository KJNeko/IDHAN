-- Hold the source rows stable until backfill and maintenance triggers commit.
LOCK TABLE tag_domains, tag_relationship_sets, tag_relationship_set_domains,
    tag_relationship_aliases, tag_relationship_parents, tag_relationship_siblings
    IN SHARE ROW EXCLUSIVE MODE;

-- Domain rules live and die with their domain. Only independent sets can be subscribed to.
CREATE TABLE tag_domain_aliases
(
    tag_domain_id smallint NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
    source_tag_id integer  NOT NULL REFERENCES tags,
    target_tag_id integer  NOT NULL REFERENCES tags,
    PRIMARY KEY (tag_domain_id, source_tag_id),
    CHECK (source_tag_id <> target_tag_id)
);

CREATE TABLE tag_domain_parents
(
    tag_domain_id smallint NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
    child_tag_id  integer  NOT NULL REFERENCES tags,
    parent_tag_id integer  NOT NULL REFERENCES tags,
    PRIMARY KEY (tag_domain_id, child_tag_id, parent_tag_id),
    CHECK (child_tag_id <> parent_tag_id)
);

CREATE TABLE tag_domain_siblings
(
    tag_domain_id smallint NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
    older_id      integer  NOT NULL REFERENCES tags,
    younger_id    integer  NOT NULL REFERENCES tags,
    PRIMARY KEY (tag_domain_id, older_id, younger_id),
    CHECK (older_id <> younger_id)
);

INSERT INTO tag_domain_aliases
SELECT owner_domain_id, source_tag_id, target_tag_id
FROM tag_relationship_sets
         JOIN tag_relationship_aliases USING (relationship_set_id)
WHERE scope = 'local';

INSERT INTO tag_domain_parents
SELECT owner_domain_id, child_tag_id, parent_tag_id
FROM tag_relationship_sets
         JOIN tag_relationship_parents USING (relationship_set_id)
WHERE scope = 'local';

INSERT INTO tag_domain_siblings
SELECT owner_domain_id, older_id, younger_id
FROM tag_relationship_sets
         JOIN tag_relationship_siblings USING (relationship_set_id)
WHERE scope = 'local';

CREATE INDEX ON tag_domain_aliases (tag_domain_id, target_tag_id);
CREATE INDEX ON tag_domain_parents (tag_domain_id, parent_tag_id);
CREATE INDEX ON tag_domain_siblings (tag_domain_id, younger_id);
CREATE INDEX ON tag_relationship_set_domains (tag_domain_id, relationship_set_id);

-- Preserve the direct relationship API. Graph construction reads the sources separately.
CREATE OR REPLACE VIEW tag_domain_relationship_sets AS
SELECT tag_domain_id, relationship_set_id
FROM tag_relationship_set_domains;

CREATE OR REPLACE VIEW tag_aliases AS
SELECT tag_domain_id, source_tag_id AS aliased_id, target_tag_id AS alias_id
FROM tag_domain_aliases
UNION
SELECT tag_domain_id, source_tag_id, target_tag_id
FROM tag_relationship_set_domains
         JOIN tag_relationship_aliases USING (relationship_set_id);

CREATE OR REPLACE VIEW tag_parents AS
SELECT tag_domain_id, child_tag_id AS child_id, parent_tag_id AS parent_id
FROM tag_domain_parents
UNION
SELECT tag_domain_id, child_tag_id, parent_tag_id
FROM tag_relationship_set_domains
         JOIN tag_relationship_parents USING (relationship_set_id);

CREATE OR REPLACE VIEW tag_siblings AS
SELECT tag_domain_id, older_id, younger_id
FROM tag_domain_siblings
UNION
SELECT tag_domain_id, older_id, younger_id
FROM tag_relationship_set_domains
         JOIN tag_relationship_siblings USING (relationship_set_id);

-- The old private rows cascade only to the originals copied above.
DELETE
FROM tag_relationship_sets
WHERE scope = 'local';
ALTER TABLE tag_relationship_set_domains
    DROP COLUMN scope,
    ADD FOREIGN KEY (relationship_set_id) REFERENCES tag_relationship_sets ON DELETE CASCADE;
ALTER TABLE tag_relationship_sets
    DROP COLUMN owner_domain_id,
    DROP COLUMN scope;

CREATE OR REPLACE FUNCTION createtagdomainpartitions() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF tag_mappings FOR VALUES IN (%s)',
                   'tag_mappings_domain_' || NEW.tag_domain_id, NEW.tag_domain_id);
    RETURN NEW;
END;
$$;
