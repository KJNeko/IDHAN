CREATE OR REPLACE FUNCTION tag_graph_edge_sql(graph_name name, source tag_graph_sources, batch text)
    RETURNS text
    LANGUAGE plpgsql AS
$$
DECLARE
    pairs text := format('SELECT %I AS src, %I AS dst FROM %I WHERE %I = $1',
                         source.from_column, source.to_column, batch, source.owner_column);
BEGIN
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
