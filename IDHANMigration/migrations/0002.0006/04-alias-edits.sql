-- A leaf alias cannot change any other compiled edge. Handle that common case
-- without recompiling a large domain. Otherwise leave the queued revision intact.
CREATE FUNCTION publish_leaf_aliases(g tag_graphs, sources integer[]) RETURNS void
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    d         smallint := g.tag_domain_id;
    label_id  integer  := ag_catalog._label_id(g.graph_name, 'Tag');
    source    tag_graph_sources;
    endpoints integer[];
BEGIN
    IF EXISTS (SELECT FROM tag_aliases WHERE tag_domain_id = d AND alias_id = ANY (sources))
        OR EXISTS (SELECT
                   FROM tag_parents
                   WHERE tag_domain_id = d
                     AND (child_id = ANY (sources) OR parent_id = ANY (sources)))
        OR EXISTS (SELECT
                   FROM tag_siblings
                   WHERE tag_domain_id = d
                     AND (older_id = ANY (sources) OR younger_id = ANY (sources))) THEN
        RETURN;
    END IF;

    CREATE TEMP TABLE leaf_aliases ON COMMIT DROP AS
    SELECT tag_domain_id, source_tag_id, target_tag_id
    FROM tag_domain_aliases
    WHERE tag_domain_id = d
      AND source_tag_id = ANY (sources)
    UNION
    SELECT d, a.source_tag_id, a.target_tag_id
    FROM tag_relationship_set_domains s
             JOIN tag_relationship_aliases a USING (relationship_set_id)
    WHERE s.tag_domain_id = d
      AND a.source_tag_id = ANY (sources)
      AND NOT EXISTS (SELECT
                      FROM tag_domain_aliases l
                      WHERE l.tag_domain_id = d
                        AND l.source_tag_id = a.source_tag_id);

    -- Chains and conflicts must go through normal flattening and validation.
    IF EXISTS (SELECT FROM leaf_aliases GROUP BY source_tag_id HAVING count(*) > 1)
        OR EXISTS (SELECT
                   FROM tag_aliases
                   WHERE tag_domain_id = d
                     AND aliased_id = ANY (ARRAY(SELECT target_tag_id FROM leaf_aliases))) THEN
        DROP TABLE leaf_aliases;
        RETURN;
    END IF;

    SELECT sources || ARRAY(SELECT target_tag_id
                            FROM effective_tag_aliases
                            WHERE tag_domain_id = d
                              AND source_tag_id = ANY (sources))
    INTO endpoints;
    DELETE FROM effective_tag_aliases WHERE tag_domain_id = d AND source_tag_id = ANY (sources);
    INSERT INTO effective_tag_aliases SELECT * FROM leaf_aliases;
    EXECUTE format('DELETE FROM %I."ALIAS" WHERE start_id=ANY(ARRAY(
                        SELECT ag_catalog._graphid($1,k::bigint+2147483649) FROM unnest($2) k))', g.graph_name)
        USING label_id,sources;
    SELECT * INTO STRICT source FROM tag_graph_sources WHERE source_table = 'tag_domain_aliases';
    EXECUTE tag_graph_edge_sql(g.graph_name, source, 'leaf_aliases') USING d,label_id;
    EXECUTE format('DELETE FROM %1$I."Tag" v
                    WHERE v.id=ANY(ARRAY(SELECT ag_catalog._graphid($1,k::bigint+2147483649) FROM unnest($2) k))
                      AND NOT EXISTS (SELECT FROM %1$I._ag_label_edge WHERE start_id=v.id)
                      AND NOT EXISTS (SELECT FROM %1$I._ag_label_edge WHERE end_id=v.id)', g.graph_name)
        USING label_id,endpoints;
    DROP TABLE leaf_aliases;
    PERFORM apply_ideal_changes(d, sources);
    UPDATE tag_graphs SET built_revision=g.revision, failed_revision=NULL, merge_error=NULL WHERE graph_id = g.graph_id;
END;
$$;

-- Run after graph_insert/update/delete. Those triggers already lock the
-- effective graph and increment its revision. Never skip over pending work.
CREATE FUNCTION finish_alias_edit() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    changes text;
    item    record;
    g       tag_graphs;
BEGIN
    changes := CASE TG_OP
                   WHEN 'INSERT' THEN 'TABLE added'
                   WHEN 'DELETE' THEN 'TABLE removed'
                   ELSE 'TABLE added UNION ALL TABLE removed'
        END;
    IF TG_TABLE_NAME = 'tag_relationship_aliases' THEN
        changes := 'SELECT tag_domain_id,source_tag_id FROM (' || changes ||
                   ') edits JOIN tag_relationship_set_domains USING(relationship_set_id)';
    END IF;
    FOR item IN EXECUTE 'SELECT tag_domain_id,array_agg(DISTINCT source_tag_id) sources
                         FROM (' || changes || ') touched GROUP BY tag_domain_id ORDER BY tag_domain_id'
        LOOP
            SELECT * INTO g FROM tag_graphs WHERE stage = 'effective' AND tag_domain_id = item.tag_domain_id;
            IF FOUND AND g.built_revision = g.revision - 1 AND cardinality(item.sources) <= 256 THEN
                PERFORM publish_leaf_aliases(g, item.sources);
            END IF;
        END LOOP;
    RETURN NULL;
END;
$$;

DO
$$
    DECLARE
        relation text;
    BEGIN
        FOREACH relation IN ARRAY ARRAY ['tag_domain_aliases','tag_relationship_aliases']
            LOOP
                EXECUTE format('CREATE TRIGGER ideal_insert AFTER INSERT ON %I REFERENCING NEW TABLE AS added
                        FOR EACH STATEMENT EXECUTE FUNCTION finish_alias_edit()', relation);
                EXECUTE format('CREATE TRIGGER ideal_delete AFTER DELETE ON %I REFERENCING OLD TABLE AS removed
                        FOR EACH STATEMENT EXECUTE FUNCTION finish_alias_edit()', relation);
                EXECUTE format('CREATE TRIGGER ideal_update AFTER UPDATE ON %I REFERENCING OLD TABLE AS removed NEW TABLE AS added
                        FOR EACH STATEMENT EXECUTE FUNCTION finish_alias_edit()', relation);
            END LOOP;
    END;
$$;
