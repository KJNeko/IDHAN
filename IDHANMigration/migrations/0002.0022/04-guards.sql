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

CREATE OR REPLACE FUNCTION sync_programs() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    edits  text;
    owners integer[];
    keys   integer[];
    d      smallint;
    p      integer;
    source tag_graph_sources;
BEGIN
    -- UPDATE contributes only edges that changed, even across multiple owners.
    IF TG_OP = 'DELETE' THEN
        IF NOT EXISTS (TABLE removed) THEN RETURN NULL; END IF;
    ELSIF NOT EXISTS (TABLE added) THEN
        RETURN NULL;
    END IF;

    edits := CASE TG_OP
                 WHEN 'INSERT' THEN 'TABLE added'
                 WHEN 'DELETE' THEN 'TABLE removed'
                 ELSE '(TABLE added EXCEPT TABLE removed) UNION ALL (TABLE removed EXCEPT TABLE added)' END;
    IF TG_TABLE_NAME = 'tag_relationship_set_domains' THEN
        FOR d IN EXECUTE format('SELECT DISTINCT tag_domain_id FROM (%s) x ORDER BY 1', edits)
            LOOP
                PERFORM select_set_program(d);
            END LOOP;
        IF NOT FOUND THEN RETURN NULL; END IF;
        DELETE
        FROM tag_programs t
        WHERE cardinality(set_ids) > 1
          AND NOT EXISTS(SELECT FROM domain_programs WHERE set_program = t.program_id);
        RETURN NULL;
    END IF;

    SELECT * INTO STRICT source FROM tag_graph_sources WHERE source_table = TG_TABLE_NAME;
    EXECUTE format('SELECT array_agg(DISTINCT %I),array_agg(DISTINCT %I) FROM (%s) x',
                   source.owner_column, source.from_column, edits) INTO owners,keys;
    IF owners IS NULL THEN RETURN NULL; END IF;
    IF source.stage = 'set' THEN
        PERFORM ensure_set_program(ARRAY [relationship_set_id])
        FROM tag_relationship_sets
        WHERE relationship_set_id = ANY (owners);
    ELSIF TG_OP <> 'INSERT' THEN
        EXECUTE format('DELETE FROM muted_ptr_rules m USING domain_programs d,(%3$s) r
            WHERE d.local_program=m.program_id AND d.tag_domain_id=r.tag_domain_id
            AND m.kind=$1 AND m.src=r.%1$I AND m.dst=r.%2$I', source.from_column, source.to_column,
                       CASE WHEN TG_OP = 'DELETE' THEN 'TABLE removed' ELSE 'TABLE removed EXCEPT TABLE added' END)
            USING lower(source.edge_label);
    END IF;
    PERFORM 1
    FROM domain_programs
    WHERE (source.stage = 'domain' AND tag_domain_id = ANY (owners))
       OR (source.stage = 'set' AND set_program IN (SELECT program_id FROM tag_programs WHERE set_ids && owners))
    ORDER BY tag_domain_id FOR UPDATE;
    FOR p IN SELECT program_id
             FROM tag_programs
             WHERE (source.stage = 'domain' AND domain_id = ANY (owners))
                OR (source.stage = 'set' AND set_ids && owners AND
                    NOT EXISTS (SELECT unnest(set_ids) EXCEPT SELECT relationship_set_id FROM tag_relationship_sets))
             ORDER BY program_id
        LOOP
            IF TG_TABLE_NAME = 'tag_domain_parents' AND TG_OP = 'DELETE' THEN
                PERFORM remove_domain_parents(p, keys);
            ELSE
                PERFORM edit_program(p, lower(source.edge_label), keys);
            END IF;
        END LOOP;
    RETURN NULL;
END;
$$;

CREATE OR REPLACE FUNCTION invalidate_program(d smallint, p integer, local_stage boolean, aliases integer[],
                                              sources integer[])
    RETURNS void
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    ids integer[];
BEGIN
    IF local_stage AND cardinality(aliases) > 0 THEN
        UPDATE active_tag_mappings m
        SET ideal_id=a.ideal
        FROM unnest(aliases) t(src)
                 LEFT JOIN program_aliases a ON a.program_id = p AND a.src = t.src
        WHERE m.tag_domain_id = d
          AND m.tag_id = t.src
          AND m.ideal_id IS DISTINCT FROM a.ideal;
    END IF;

    SELECT array_agg(record_id ORDER BY record_id)
    INTO ids
    FROM (SELECT record_id
          FROM active_tag_mappings
          WHERE local_stage
            AND tag_domain_id = d
            AND tag_id = ANY (aliases)
          UNION
          SELECT record_id
          FROM resolved_tag_mappings
          WHERE NOT local_stage
            AND tag_domain_id = d
            AND domain_visible
            AND tag_id = ANY (aliases)
          UNION
          SELECT record_id
          FROM resolved_tag_mappings
          WHERE tag_domain_id = d
            AND tag_id = ANY (sources)
            AND CASE WHEN local_stage THEN domain_candidate ELSE set_candidate END) records;
    IF ids IS NULL THEN RETURN; END IF;
    PERFORM refresh_mapping_records(d, ids, local_stage, cardinality(aliases) > 0);
END;
$$;

CREATE OR REPLACE FUNCTION prune_display_counts() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    -- ON CONFLICT runs UPDATE triggers even on an insert-only batch.
    IF NOT EXISTS (SELECT FROM changed WHERE display_count = 0 AND storage_count = 0) THEN
        RETURN NULL;
    END IF;

    DELETE
    FROM tag_counts c USING changed t
    WHERE c.tag_id = t.tag_id
      AND c.tag_domain_id = t.tag_domain_id
      AND t.display_count = 0
      AND t.storage_count = 0
      AND c.display_count = 0
      AND c.storage_count = 0;
    RETURN NULL;
END;
$$;
