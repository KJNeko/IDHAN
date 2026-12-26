CREATE TABLE set_rule_support
(
    tag_domain_id smallint NOT NULL REFERENCES tag_domains ON DELETE CASCADE,
    kind          text     NOT NULL CHECK (kind IN ('parent', 'suppression')),
    src           integer  NOT NULL,
    dst           integer  NOT NULL,
    ideal_src     integer  NOT NULL,
    ideal_dst     integer  NOT NULL,
    PRIMARY KEY (tag_domain_id, kind, src, dst)
);

CREATE VIEW resolved_set_rule_sources AS
SELECT r.*, coalesce(a.ideal_id, r.src) AS ideal_src, coalesce(b.ideal_id, r.dst) AS ideal_dst
FROM set_rule_sources r
         LEFT JOIN flattened_set_aliases a ON a.tag_domain_id = r.tag_domain_id AND a.source_tag_id = r.src
         LEFT JOIN flattened_set_aliases b ON b.tag_domain_id = r.tag_domain_id AND b.source_tag_id = r.dst;

INSERT INTO set_rule_support
SELECT *
FROM resolved_set_rule_sources;
CREATE INDEX ON set_rule_support (tag_domain_id, src);
CREATE INDEX ON set_rule_support (tag_domain_id, dst);
CREATE INDEX ON set_rule_support (tag_domain_id, ideal_src, ideal_dst, kind);
CREATE INDEX ON set_rule_support (tag_domain_id, ideal_dst, ideal_src, kind);
ANALYZE set_rule_support;

CREATE FUNCTION renormalize_set_rules() RETURNS trigger
    LANGUAGE plpgsql
    SET jit = off AS
$$
BEGIN
    -- The flattened table emits only changed sources. UNION handles a single
    -- edit changing both endpoints and permits indexed probes in each direction.
    WITH touched AS (SELECT s.tag_domain_id, s.kind, s.src, s.dst
                     FROM changed c
                              JOIN set_rule_support s ON s.tag_domain_id = c.tag_domain_id AND s.src = c.source_tag_id
                     UNION
                     SELECT s.tag_domain_id, s.kind, s.src, s.dst
                     FROM changed c
                              JOIN set_rule_support s ON s.tag_domain_id = c.tag_domain_id AND s.dst = c.source_tag_id)
    UPDATE set_rule_support s
    SET ideal_src=coalesce(a.ideal_id, t.src),
        ideal_dst=coalesce(b.ideal_id, t.dst)
    FROM touched t
             LEFT JOIN flattened_set_aliases a ON a.tag_domain_id = t.tag_domain_id AND a.source_tag_id = t.src
             LEFT JOIN flattened_set_aliases b ON b.tag_domain_id = t.tag_domain_id AND b.source_tag_id = t.dst
    WHERE (s.tag_domain_id, s.kind, s.src, s.dst) = (t.tag_domain_id, t.kind, t.src, t.dst)
      AND (s.ideal_src, s.ideal_dst) IS DISTINCT FROM (coalesce(a.ideal_id, t.src), coalesce(b.ideal_id, t.dst));
    RETURN NULL;
END;
$$;

CREATE TRIGGER normalize_alias_insert
    AFTER INSERT
    ON flattened_set_aliases
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION renormalize_set_rules();
CREATE TRIGGER normalize_alias_update
    AFTER UPDATE
    ON flattened_set_aliases
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION renormalize_set_rules();
CREATE TRIGGER normalize_alias_delete
    AFTER DELETE
    ON flattened_set_aliases
    REFERENCING OLD TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION renormalize_set_rules();
