-- Install derived relations, backfill and switch the readers in one transaction.
BEGIN;
LOCK TABLE tag_domains, tag_relationship_sets, tag_relationship_set_domains,
    tag_relationship_aliases, tag_relationship_parents, tag_relationship_siblings
    IN SHARE ROW EXCLUSIVE MODE;

CREATE TABLE active_tag_aliases
(
    tag_domain_id SMALLINT NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
    source_id     INTEGER  NOT NULL,
    direct_id     INTEGER  NOT NULL,
    target_id     INTEGER  NOT NULL,
    PRIMARY KEY (tag_domain_id, source_id)
);
CREATE INDEX ON active_tag_aliases (tag_domain_id, direct_id);
CREATE INDEX ON active_tag_aliases (tag_domain_id, target_id) INCLUDE (source_id);
