-- Graph names are database-wide. Keep them independent of display names, schema
-- names and owner IDs, which may be reused in another application schema.
CREATE TABLE tag_graphs
(
    graph_id            uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    graph_name          name GENERATED ALWAYS AS (('idhan_' || replace(graph_id::text, '-', ''))::name) STORED UNIQUE,
    stage               text   NOT NULL CHECK (stage IN ('domain', 'set', 'effective')),
    tag_domain_id       smallint REFERENCES tag_domains ON DELETE CASCADE,
    relationship_set_id integer REFERENCES tag_relationship_sets ON DELETE CASCADE,
    revision            bigint NOT NULL  DEFAULT 1,
    built_revision      bigint,
    CHECK ((stage = 'set') = (relationship_set_id IS NOT NULL)),
    CHECK ((stage <> 'set') = (tag_domain_id IS NOT NULL)),
    CHECK (built_revision BETWEEN 1 AND revision),
    UNIQUE (tag_domain_id, stage),
    UNIQUE (relationship_set_id)
);

-- AGE owns its labels and indexes. Source graphs contain direct edges only.
-- An effective graph starts unpublished until a separate merge has succeeded.
CREATE FUNCTION manage_tag_graph() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    IF TG_OP = 'DELETE' THEN
        PERFORM ag_catalog.drop_graph(OLD.graph_name, true);
        RETURN OLD;
    END IF;

    PERFORM ag_catalog.create_graph(NEW.graph_name);
    EXECUTE format('SELECT ag_catalog.create_vlabel(%L, ''Tag'')', NEW.graph_name);
    EXECUTE format('SELECT ag_catalog.create_elabel(%L, ''ALIAS'')', NEW.graph_name);
    EXECUTE format('SELECT ag_catalog.create_elabel(%L, ''PARENT'')', NEW.graph_name);
    EXECUTE format('SELECT ag_catalog.create_elabel(%L, ''SUPPRESSES'')', NEW.graph_name);
    RETURN NEW;
END;
$$;

CREATE TRIGGER manage_tag_graph
    AFTER INSERT OR DELETE
    ON tag_graphs
    FOR EACH ROW
EXECUTE FUNCTION manage_tag_graph();

CREATE FUNCTION register_tag_graphs() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    IF TG_TABLE_NAME = 'tag_domains' THEN
        INSERT INTO tag_graphs (stage, tag_domain_id, built_revision)
        VALUES ('domain', NEW.tag_domain_id, 1),
               ('effective', NEW.tag_domain_id, NULL);
    ELSE
        INSERT INTO tag_graphs (stage, relationship_set_id, built_revision)
        VALUES ('set', NEW.relationship_set_id, 1);
    END IF;
    RETURN NEW;
END;
$$;

CREATE TRIGGER register_domain_graphs
    AFTER INSERT
    ON tag_domains
    FOR EACH ROW
EXECUTE FUNCTION register_tag_graphs();
CREATE TRIGGER register_set_graph
    AFTER INSERT
    ON tag_relationship_sets
    FOR EACH ROW
EXECUTE FUNCTION register_tag_graphs();

INSERT INTO tag_graphs (stage, tag_domain_id)
SELECT stage, tag_domain_id
FROM tag_domains
         CROSS JOIN (VALUES ('domain'), ('effective')) AS stages(stage);
INSERT INTO tag_graphs (stage, relationship_set_id)
SELECT 'set', relationship_set_id
FROM tag_relationship_sets;

-- Each relationship table has one directed edge per pair. Use the same mapping
-- for the initial load, repairs and the statement-level transition tables.
CREATE VIEW tag_graph_sources (stage, owner_column, source_table, edge_label, from_column, to_column) AS
VALUES ('domain', 'tag_domain_id', 'tag_domain_aliases', 'ALIAS', 'source_tag_id', 'target_tag_id'),
       ('domain', 'tag_domain_id', 'tag_domain_parents', 'PARENT', 'child_tag_id', 'parent_tag_id'),
       ('domain', 'tag_domain_id', 'tag_domain_siblings', 'SUPPRESSES', 'older_id', 'younger_id'),
       ('set', 'relationship_set_id', 'tag_relationship_aliases', 'ALIAS', 'source_tag_id', 'target_tag_id'),
       ('set', 'relationship_set_id', 'tag_relationship_parents', 'PARENT', 'child_tag_id', 'parent_tag_id'),
       ('set', 'relationship_set_id', 'tag_relationship_siblings', 'SUPPRESSES', 'older_id', 'younger_id');

-- Reserve a positive range of AGE entry IDs for the entire signed integer tag
-- key space. The label ID is local to this graph. Never identify a tag by text.
-- Transition tables are visible only to the trigger itself. Return a single
-- statement for the caller to execute, binding the owner and AGE label IDs.
CREATE FUNCTION tag_graph_edge_sql(graph_name name, source tag_graph_sources, batch text)
    RETURNS text
    LANGUAGE plpgsql AS
$$
DECLARE
    pairs text := format('SELECT %I AS src, %I AS dst FROM %I WHERE %I = $1',
                         source.from_column, source.to_column, batch, source.owner_column);
BEGIN
    IF batch = 'removed' THEN
        RETURN format('DELETE FROM %I.%I e USING (%s) p
                       WHERE e.start_id = ag_catalog._graphid($2, p.src::bigint + 2147483649)
                         AND e.end_id = ag_catalog._graphid($2, p.dst::bigint + 2147483649)',
                      graph_name, source.edge_label, pairs);
    END IF;

    RETURN format('WITH pairs AS (%s), vertices AS (
                       INSERT INTO %I."Tag" (id, properties)
                       SELECT ag_catalog._graphid($2, k::bigint + 2147483649),
                              ag_catalog.agtype_build_map(''tag_id'', k)
                       FROM (SELECT src AS k FROM pairs UNION SELECT dst FROM pairs) keys
                       ON CONFLICT (id) DO NOTHING
                   )
                   INSERT INTO %I.%I (start_id, end_id)
                   SELECT ag_catalog._graphid($2, src::bigint + 2147483649),
                          ag_catalog._graphid($2, dst::bigint + 2147483649)
                   FROM pairs', pairs, graph_name, graph_name, source.edge_label);
END;
$$;

-- Rebuild in one transaction. Readers keep seeing the previous committed graph.
CREATE FUNCTION rebuild_tag_graph(requested_id uuid) RETURNS void
    LANGUAGE plpgsql AS
$$
DECLARE
    g      tag_graphs;
    source tag_graph_sources;
BEGIN
    SELECT * INTO STRICT g FROM tag_graphs WHERE graph_id = requested_id FOR UPDATE;
    IF g.stage = 'effective' THEN
        RAISE EXCEPTION 'Effective graphs require a relationship merge';
    END IF;
    EXECUTE format('DELETE FROM %I._ag_label_edge', g.graph_name);
    EXECUTE format('DELETE FROM %I."Tag"', g.graph_name);
    FOR source IN SELECT * FROM tag_graph_sources WHERE stage = g.stage
        LOOP
            EXECUTE tag_graph_edge_sql(g.graph_name, source, source.source_table)
                USING coalesce(g.tag_domain_id, g.relationship_set_id), ag_catalog._label_id(g.graph_name, 'Tag')::integer;
        END LOOP;
    UPDATE tag_graphs SET built_revision = revision WHERE graph_id = g.graph_id;
END;
$$;

SELECT rebuild_tag_graph(graph_id)
FROM tag_graphs
WHERE stage <> 'effective';
