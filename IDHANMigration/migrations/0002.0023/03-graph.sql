CREATE FUNCTION tag_graph_edge_sql(graph_name name, source tag_graph_sources, batch text, changed_only boolean)
    RETURNS text
    LANGUAGE plpgsql AS
$$
DECLARE
    pairs text := format('SELECT %I AS src, %I AS dst FROM %I WHERE %I = $1',
                         source.from_column, source.to_column, batch, source.owner_column);
BEGIN
    IF changed_only THEN
        pairs := pairs || format(' EXCEPT SELECT %I, %I FROM %I WHERE %I = $1',
                                 source.from_column, source.to_column,
                                 CASE batch WHEN 'removed' THEN 'added' ELSE 'removed' END,
                                 source.owner_column);
    END IF;

    -- Both domain and set aliases have one outgoing edge per source.
    -- Probing end_id too can scan the same popular target once per removal.
    IF batch = 'removed' AND source.edge_label = 'ALIAS' THEN
        RETURN format('DELETE FROM %I.%I e USING (%s) p
                       WHERE e.start_id = ag_catalog._graphid($2, p.src::bigint + 2147483649)',
                      graph_name, source.edge_label, pairs);
    END IF;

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

-- Full graph builds still consume the entire source table.
CREATE OR REPLACE FUNCTION tag_graph_edge_sql(graph_name name, source tag_graph_sources, batch text)
    RETURNS text
    LANGUAGE sql AS
$$
SELECT tag_graph_edge_sql(graph_name, source, batch, false)
$$;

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
    -- UPDATE contributes only edges that changed, even across multiple owners.
    IF TG_OP = 'DELETE' THEN
        IF NOT EXISTS (TABLE removed) THEN RETURN NULL; END IF;
    ELSIF NOT EXISTS (TABLE added) THEN
        RETURN NULL;
    END IF;

    SELECT * INTO STRICT source FROM tag_graph_sources WHERE source_table = TG_TABLE_NAME;
    owner_column := source.owner_column;

    changed := CASE TG_OP
                   WHEN 'INSERT' THEN 'SELECT %1$I FROM added'
                   WHEN 'DELETE' THEN 'SELECT %1$I FROM removed'
                   ELSE '(TABLE added EXCEPT TABLE removed) UNION ALL (TABLE removed EXCEPT TABLE added)'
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
                EXECUTE tag_graph_edge_sql(g.graph_name, source, 'removed', TG_OP = 'UPDATE') USING owner_id, label_id;
            END IF;
            IF TG_OP <> 'DELETE' THEN
                EXECUTE tag_graph_edge_sql(g.graph_name, source, 'added', TG_OP = 'UPDATE') USING owner_id, label_id;
            END IF;
            -- Only endpoints of removed edges can have become isolated.
            IF TG_OP <> 'INSERT' THEN
                EXECUTE format('WITH lost AS (%5$s)
                            DELETE FROM %1$I."Tag" v
                            USING (SELECT %2$I AS k FROM lost WHERE %4$I = $1
                                   UNION SELECT %3$I FROM lost WHERE %4$I = $1) endpoints
                            WHERE v.id = ag_catalog._graphid($2, k::bigint + 2147483649)
                              AND NOT EXISTS (SELECT FROM %1$I._ag_label_edge WHERE start_id = v.id)
                              AND NOT EXISTS (SELECT FROM %1$I._ag_label_edge WHERE end_id = v.id)',
                               g.graph_name, source.from_column, source.to_column, owner_column,
                               CASE
                                   WHEN TG_OP = 'UPDATE' THEN 'TABLE removed EXCEPT TABLE added'
                                   ELSE 'TABLE removed' END)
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
