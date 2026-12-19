LOCK TABLE tag_domains, tag_domain_aliases, tag_domain_parents, tag_domain_siblings
    IN SHARE ROW EXCLUSIVE MODE;

-- Keep separate support for rules that collapse to the same pair. The original
-- keys also let us repair either endpoint when a flattened alias changes.
CREATE VIEW domain_rule_sources AS
SELECT tag_domain_id, 'parent'::text AS kind, child_tag_id AS src, parent_tag_id AS dst
FROM tag_domain_parents
UNION ALL
SELECT tag_domain_id, 'suppression', older_id, younger_id
FROM tag_domain_siblings;

CREATE TABLE domain_rule_support
(
    tag_domain_id smallint NOT NULL,
    kind          text     NOT NULL CHECK (kind IN ('parent', 'suppression')),
    src           integer  NOT NULL,
    dst           integer  NOT NULL,
    ideal_src     integer  NOT NULL,
    ideal_dst     integer  NOT NULL,
    PRIMARY KEY (tag_domain_id, kind, src, dst)
);

CREATE VIEW resolved_domain_rule_sources AS
SELECT r.*, coalesce(a.ideal_id, r.src) AS ideal_src, coalesce(b.ideal_id, r.dst) AS ideal_dst
FROM domain_rule_sources r
         LEFT JOIN flattened_tag_aliases a ON a.tag_domain_id = r.tag_domain_id AND a.source_tag_id = r.src
         LEFT JOIN flattened_tag_aliases b ON b.tag_domain_id = r.tag_domain_id AND b.source_tag_id = r.dst;

INSERT INTO domain_rule_support
SELECT *
FROM resolved_domain_rule_sources;
CREATE INDEX ON domain_rule_support (tag_domain_id, src);
CREATE INDEX ON domain_rule_support (tag_domain_id, dst);
CREATE INDEX ON domain_rule_support (tag_domain_id, ideal_src, ideal_dst, kind);
CREATE INDEX ON domain_rule_support (tag_domain_id, ideal_dst, ideal_src, kind);
ANALYZE domain_rule_support;

-- graph_* locks the owner before these statement triggers run. Use the new
-- snapshot after the lock, including for moves between domains.
CREATE FUNCTION sync_domain_rules() RETURNS trigger
    LANGUAGE plpgsql
    SET jit = off AS
$$
DECLARE
    kind_name text := TG_ARGV[0];
BEGIN
    IF TG_OP <> 'INSERT' THEN
        EXECUTE format('DELETE FROM domain_rule_support s USING removed r
                        WHERE s.tag_domain_id=r.tag_domain_id AND s.kind=$1
                          AND s.src=r.%I AND s.dst=r.%I', TG_ARGV[1], TG_ARGV[2])
            USING kind_name;
    END IF;
    IF TG_OP <> 'DELETE' THEN
        EXECUTE format('INSERT INTO domain_rule_support
                        SELECT r.tag_domain_id, $1, r.%1$I, r.%2$I,
                               coalesce(a.ideal_id,r.%1$I), coalesce(b.ideal_id,r.%2$I)
                        FROM added r
                        LEFT JOIN flattened_tag_aliases a
                          ON a.tag_domain_id=r.tag_domain_id AND a.source_tag_id=r.%1$I
                        LEFT JOIN flattened_tag_aliases b
                          ON b.tag_domain_id=r.tag_domain_id AND b.source_tag_id=r.%2$I',
                       TG_ARGV[1], TG_ARGV[2])
            USING kind_name;
    END IF;
    RETURN NULL;
END;
$$;

DO
$$
    DECLARE
        source  tag_graph_sources;
        handler text;
    BEGIN
        FOR source IN SELECT * FROM tag_graph_sources WHERE stage = 'domain' AND edge_label <> 'ALIAS'
            LOOP
                handler := format('sync_domain_rules(%L,%L,%L)',
                                  CASE source.edge_label WHEN 'PARENT' THEN 'parent' ELSE 'suppression' END,
                                  source.from_column, source.to_column);
                EXECUTE format('CREATE TRIGGER sync_rule_insert AFTER INSERT ON %I REFERENCING NEW TABLE AS added
                        FOR EACH STATEMENT EXECUTE FUNCTION %s', source.source_table, handler);
                EXECUTE format('CREATE TRIGGER sync_rule_delete AFTER DELETE ON %I REFERENCING OLD TABLE AS removed
                        FOR EACH STATEMENT EXECUTE FUNCTION %s', source.source_table, handler);
                EXECUTE format('CREATE TRIGGER sync_rule_update AFTER UPDATE ON %I
                        REFERENCING OLD TABLE AS removed NEW TABLE AS added
                        FOR EACH STATEMENT EXECUTE FUNCTION %s', source.source_table, handler);
            END LOOP;
    END;
$$;

CREATE FUNCTION renormalize_domain_rules() RETURNS trigger
    LANGUAGE plpgsql
    SET jit = off AS
$$
BEGIN
    -- The flattened table emits only changed sources. UNION handles a single
    -- edit changing both endpoints and permits indexed probes in each direction.
    WITH touched AS (SELECT s.tag_domain_id, s.kind, s.src, s.dst
                     FROM changed c
                              JOIN domain_rule_support s
                                   ON s.tag_domain_id = c.tag_domain_id AND s.src = c.source_tag_id
                     UNION
                     SELECT s.tag_domain_id, s.kind, s.src, s.dst
                     FROM changed c
                              JOIN domain_rule_support s
                                   ON s.tag_domain_id = c.tag_domain_id AND s.dst = c.source_tag_id)
    UPDATE domain_rule_support s
    SET ideal_src=coalesce(a.ideal_id, t.src),
        ideal_dst=coalesce(b.ideal_id, t.dst)
    FROM touched t
             LEFT JOIN flattened_tag_aliases a ON a.tag_domain_id = t.tag_domain_id AND a.source_tag_id = t.src
             LEFT JOIN flattened_tag_aliases b ON b.tag_domain_id = t.tag_domain_id AND b.source_tag_id = t.dst
    WHERE (s.tag_domain_id, s.kind, s.src, s.dst) = (t.tag_domain_id, t.kind, t.src, t.dst)
      AND (s.ideal_src, s.ideal_dst) IS DISTINCT FROM (coalesce(a.ideal_id, t.src), coalesce(b.ideal_id, t.dst));
    RETURN NULL;
END;
$$;

CREATE TRIGGER normalize_alias_insert
    AFTER INSERT
    ON flattened_tag_aliases
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION renormalize_domain_rules();
CREATE TRIGGER normalize_alias_update
    AFTER UPDATE
    ON flattened_tag_aliases
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION renormalize_domain_rules();
CREATE TRIGGER normalize_alias_delete
    AFTER DELETE
    ON flattened_tag_aliases
    REFERENCING OLD TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION renormalize_domain_rules();
