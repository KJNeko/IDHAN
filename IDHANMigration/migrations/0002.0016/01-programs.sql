-- Retain the source graphs in AGE. A program is the compiled version of
-- either one domain or an unordered selection of sets, never both.
LOCK TABLE tag_domains,tag_relationship_sets,tag_relationship_set_domains,
    tag_domain_aliases,tag_domain_parents,tag_domain_siblings,
    tag_relationship_aliases,tag_relationship_parents,tag_relationship_siblings,
    tag_mappings,file_info IN SHARE ROW EXCLUSIVE MODE;

DROP TRIGGER schedule_tag_merge ON tag_graphs;
DROP TRIGGER initialize_resolved_domain ON tag_domains;
DROP TRIGGER clear_resolved_domain ON tag_domains;
DROP TRIGGER invalidate_cycle_policy ON tag_domains;
DROP TRIGGER manage_domain_alias_partition ON tag_domains;
DROP TRIGGER manage_domain_results ON tag_domains;
DROP TRIGGER manage_set_results ON tag_domains;
DROP TRIGGER lock_assigned_set ON tag_relationship_set_domains;
DO
$$
    DECLARE
        t record;
    BEGIN
        FOR t IN
            SELECT tgname, tgrelid::regclass AS rel
            FROM pg_trigger
            WHERE tgfoid IN ('finish_alias_edit()'::regprocedure, 'sync_domain_aliases()'::regprocedure,
                             'sync_domain_rules()'::regprocedure, 'sync_set_sources()'::regprocedure)
            LOOP
                EXECUTE format('DROP TRIGGER %I ON %s', t.tgname, t.rel);
            END LOOP;
    END;
$$;

DROP TRIGGER graph_insert ON tag_relationship_set_domains;
DROP TRIGGER graph_update ON tag_relationship_set_domains;
DROP TRIGGER graph_delete ON tag_relationship_set_domains;
DELETE
FROM tag_graphs
WHERE stage = 'effective';
ALTER TABLE tag_graphs
    ADD CHECK (stage IN ('domain', 'set'));

-- Mirror direct edges in AGE without scheduling an effective graph rebuild.
CREATE OR REPLACE FUNCTION sync_tag_graphs() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    source       tag_graph_sources;
    owner_column text;
    changed      text;
    owners       integer[];
    g            tag_graphs;
    owner_id     integer;
    label_id     integer;
BEGIN
    SELECT * INTO STRICT source FROM tag_graph_sources WHERE source_table = TG_TABLE_NAME;
    owner_column := source.owner_column;

    changed := CASE TG_OP
                   WHEN 'INSERT' THEN 'SELECT %1$I FROM added'
                   WHEN 'DELETE' THEN 'SELECT %1$I FROM removed'
                   ELSE 'SELECT %1$I FROM added UNION ALL SELECT %1$I FROM removed'
        END;
    EXECUTE format('SELECT array_agg(DISTINCT %1$I) FROM (' || changed || ') changes', owner_column)
        INTO owners;
    IF owners IS NULL THEN
        RETURN NULL;
    END IF;

    FOR g IN
        SELECT *
        FROM tag_graphs
        WHERE stage = source.stage
          AND coalesce(tag_domain_id, relationship_set_id) = ANY (owners)
        ORDER BY graph_id FOR UPDATE
        LOOP
            owner_id := coalesce(g.tag_domain_id, g.relationship_set_id);
            label_id := ag_catalog._label_id(g.graph_name, 'Tag');
            IF TG_OP <> 'INSERT' THEN
                EXECUTE tag_graph_edge_sql(g.graph_name, source, 'removed') USING owner_id, label_id;
            END IF;
            IF TG_OP <> 'DELETE' THEN
                EXECUTE tag_graph_edge_sql(g.graph_name, source, 'added') USING owner_id, label_id;
            END IF;
            -- Only endpoints of removed edges can have become isolated.
            IF TG_OP <> 'INSERT' THEN
                EXECUTE format('DELETE FROM %1$I."Tag" v
                            USING (SELECT %2$I AS k FROM removed WHERE %4$I = $1
                                   UNION SELECT %3$I FROM removed WHERE %4$I = $1) endpoints
                            WHERE v.id = ag_catalog._graphid($2, k::bigint + 2147483649)
                              AND NOT EXISTS (SELECT FROM %1$I._ag_label_edge WHERE start_id = v.id)
                              AND NOT EXISTS (SELECT FROM %1$I._ag_label_edge WHERE end_id = v.id)',
                               g.graph_name, source.from_column, source.to_column, owner_column)
                    USING owner_id, label_id;
            END IF;
            UPDATE tag_graphs
            SET revision       = revision + 1,
                built_revision = revision + 1
            WHERE graph_id = g.graph_id;
        END LOOP;

    RETURN NULL;
END;
$$;

CREATE OR REPLACE FUNCTION register_tag_graphs() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    IF TG_TABLE_NAME = 'tag_domains' THEN
        INSERT INTO tag_graphs(stage, tag_domain_id, built_revision) VALUES ('domain', NEW.tag_domain_id, 1);
    ELSE
        INSERT INTO tag_graphs(stage, relationship_set_id, built_revision) VALUES ('set', NEW.relationship_set_id, 1);
    END IF;
    RETURN NEW;
END;
$$;

CREATE TABLE tag_programs
(
    program_id integer GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    domain_id  smallint UNIQUE REFERENCES tag_domains ON DELETE CASCADE,
    set_ids    integer[] UNIQUE,
    CHECK ((domain_id IS NULL) <> (set_ids IS NULL)),
    CHECK (cardinality(set_ids) > 0)
);
CREATE INDEX tag_programs_by_set ON tag_programs USING gin (set_ids);

CREATE TABLE domain_programs
(
    tag_domain_id smallint PRIMARY KEY REFERENCES tag_domains ON DELETE CASCADE,
    local_program integer NOT NULL UNIQUE REFERENCES tag_programs ON DELETE CASCADE,
    set_program   integer REFERENCES tag_programs
);
CREATE INDEX ON domain_programs (set_program);

CREATE TABLE program_aliases
(
    program_id integer REFERENCES tag_programs ON DELETE CASCADE,
    src        integer NOT NULL,
    dst        integer NOT NULL,
    ideal      integer,
    PRIMARY KEY (program_id, src),
    CHECK (src <> ideal)
);
CREATE INDEX ON program_aliases (program_id, dst);
CREATE INDEX ON program_aliases (program_id, ideal);

CREATE TABLE program_rule_support
(
    program_id integer REFERENCES tag_programs ON DELETE CASCADE,
    kind       text    NOT NULL CHECK (kind IN ('parent', 'suppresses')),
    src        integer NOT NULL,
    dst        integer NOT NULL,
    ideal_src  integer NOT NULL,
    ideal_dst  integer NOT NULL,
    PRIMARY KEY (program_id, kind, src, dst)
);
CREATE INDEX ON program_rule_support (program_id, src);
CREATE INDEX ON program_rule_support (program_id, dst);
CREATE INDEX ON program_rule_support (program_id, ideal_src, kind, ideal_dst);
CREATE INDEX ON program_rule_support (program_id, ideal_dst, kind, ideal_src);

CREATE TABLE program_paths
(
    program_id integer REFERENCES tag_programs ON DELETE CASCADE,
    kind       text    NOT NULL CHECK (kind IN ('parent', 'suppresses')),
    src        integer NOT NULL,
    dst        integer NOT NULL,
    is_direct  boolean NOT NULL,
    PRIMARY KEY (program_id, kind, src, dst),
    CHECK (src <> dst)
);
CREATE INDEX ON program_paths (program_id, kind, dst, src);

-- Only grandfather exact cyclic edges found in the existing PTR snapshot.
-- Deleting or replacing a rule retires its exception permanently.
CREATE TABLE muted_ptr_rules
(
    program_id integer REFERENCES tag_programs ON DELETE CASCADE,
    kind       text    NOT NULL,
    src        integer NOT NULL,
    dst        integer NOT NULL,
    PRIMARY KEY (program_id, kind, src, dst)
);

INSERT INTO tag_programs(domain_id)
SELECT tag_domain_id
FROM tag_domains;
INSERT INTO domain_programs(tag_domain_id, local_program)
SELECT domain_id, program_id
FROM tag_programs;
INSERT INTO muted_ptr_rules
SELECT p.local_program, 'alias', a.source_tag_id, a.target_tag_id
FROM tag_domain_aliases a
         JOIN domain_programs p USING (tag_domain_id)
         JOIN tag_domains d USING (tag_domain_id)
         LEFT JOIN flattened_tag_aliases f USING (tag_domain_id, source_tag_id)
WHERE f.ideal_id IS NULL
  AND lower(d.domain_name) IN ('public tag repository', 'ptr')
UNION ALL
SELECT p.local_program, CASE s.kind WHEN 'parent' THEN 'parent' ELSE 'suppresses' END, s.src, s.dst
FROM domain_rule_support s
         JOIN domain_programs p USING (tag_domain_id)
         JOIN tag_domains d USING (tag_domain_id)
WHERE lower(d.domain_name) IN ('public tag repository', 'ptr')
  AND (s.ideal_src = s.ideal_dst OR EXISTS (SELECT
                                            FROM muted_domain_edges m
                                            WHERE m.tag_domain_id = s.tag_domain_id
                                              AND m.src = s.ideal_src
                                              AND m.dst = s.ideal_dst));

DO
$$
    DECLARE
        amount bigint;
    BEGIN
        SELECT count(*) INTO amount FROM muted_ptr_rules;
        IF amount > 0 THEN
            RAISE WARNING 'Muted % historical PTR rules. See muted_ptr_rules for exact endpoints.',amount;
        END IF;
    END;
$$;

CREATE VIEW program_edges AS
SELECT DISTINCT program_id, kind, ideal_src AS src, ideal_dst AS dst
FROM program_rule_support;

CREATE FUNCTION program_label(p integer) RETURNS text
    LANGUAGE sql
    STABLE AS
$$
SELECT CASE
           WHEN domain_id IS NOT NULL THEN 'domain ' || domain_id
           ELSE format('sets %s (domains %s)',
                       (SELECT string_agg(name || ' #' || relationship_set_id, ', ' ORDER BY relationship_set_id)
                        FROM tag_relationship_sets
                        WHERE relationship_set_id = ANY (set_ids)),
                       (SELECT string_agg(tag_domain_id::text, ', ') FROM domain_programs WHERE set_program = p)) END
FROM tag_programs
WHERE program_id = p
$$;

CREATE FUNCTION program_alias_path(p integer, start_id integer) RETURNS text
    LANGUAGE sql
    STABLE AS
$$
WITH RECURSIVE walk(id, path) AS (SELECT start_id, describe_tag(start_id)
                                  UNION ALL
                                  SELECT a.dst, w.path || ' -[alias]-> ' || describe_tag(a.dst)
                                  FROM walk w
                                           JOIN program_aliases a ON a.program_id = p AND a.src = w.id)
SELECT path
FROM walk
ORDER BY length(path) DESC
LIMIT 1
$$;
