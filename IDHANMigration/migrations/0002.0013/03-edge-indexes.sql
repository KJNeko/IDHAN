-- Exact pair lookups avoid intersecting two large endpoint bitmaps for
-- every removed edge when a batch shares a parent or suppression target.
CREATE FUNCTION index_tag_rule_edges(graph_schema name) RETURNS void
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('CREATE INDEX ON %I."PARENT" (start_id, end_id)', graph_schema);
    EXECUTE format('CREATE INDEX ON %I."SUPPRESSES" (start_id, end_id)', graph_schema);
END;
$$;

SELECT index_tag_rule_edges(graph_name)
FROM tag_graphs
WHERE stage IN ('domain', 'set');

CREATE FUNCTION index_new_tag_rule_edges() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    PERFORM index_tag_rule_edges(NEW.graph_name);
    RETURN NULL;
END;
$$;

-- Runs after manage_tag_graph creates the labels.
CREATE TRIGGER setup_tag_rule_indexes
    AFTER INSERT
    ON tag_graphs
    FOR EACH ROW
    WHEN (NEW.stage IN ('domain', 'set'))
EXECUTE FUNCTION index_new_tag_rule_edges();
