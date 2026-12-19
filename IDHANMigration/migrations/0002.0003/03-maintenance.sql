-- Process a bulk edit once per affected owner, including both sides of an
-- UPDATE that moves a relationship. The registry row serializes rebuilds and
-- writes to the same graph. Never rebuild a subscriber inside a source edit.
CREATE FUNCTION sync_tag_graphs() RETURNS trigger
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
    IF TG_TABLE_NAME = 'tag_relationship_set_domains' THEN
        owner_column := 'tag_domain_id';
    ELSE
        SELECT * INTO STRICT source FROM tag_graph_sources WHERE source_table = TG_TABLE_NAME;
        owner_column := source.owner_column;
    END IF;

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

    IF source.stage = 'set' THEN
        SELECT array_agg(DISTINCT tag_domain_id)
        INTO owners
        FROM tag_relationship_set_domains
        WHERE relationship_set_id = ANY (owners);
    END IF;
    UPDATE tag_graphs
    SET revision = revision + 1
    WHERE stage = 'effective'
      AND tag_domain_id = ANY (owners);
    RETURN NULL;
END;
$$;

DO
$$
    DECLARE
        relation text;
    BEGIN
        FOR relation IN SELECT source_table FROM tag_graph_sources UNION ALL SELECT 'tag_relationship_set_domains'
            LOOP
                EXECUTE format('CREATE TRIGGER graph_insert AFTER INSERT ON %I
                        REFERENCING NEW TABLE AS added
                        FOR EACH STATEMENT EXECUTE FUNCTION sync_tag_graphs()', relation);
                EXECUTE format('CREATE TRIGGER graph_delete AFTER DELETE ON %I
                        REFERENCING OLD TABLE AS removed
                        FOR EACH STATEMENT EXECUTE FUNCTION sync_tag_graphs()', relation);
                EXECUTE format('CREATE TRIGGER graph_update AFTER UPDATE ON %I
                        REFERENCING OLD TABLE AS removed NEW TABLE AS added
                        FOR EACH STATEMENT EXECUTE FUNCTION sync_tag_graphs()', relation);
            END LOOP;
    END;
$$;
