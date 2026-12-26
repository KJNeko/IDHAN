-- A common case for rating rules. If no hidden tag can supply another
-- parent, an edit can change only the visibility of its destinations.
CREATE FUNCTION refresh_leaf_suppression(d smallint, p integer, local_stage boolean, targets integer[])
    RETURNS boolean
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
BEGIN
    IF EXISTS (SELECT
               FROM program_paths e
               WHERE e.program_id = p
                 AND e.kind = 'parent'
                 AND (e.src = ANY (targets) OR EXISTS (SELECT
                                                       FROM program_paths s
                                                       WHERE s.program_id = p
                                                         AND s.kind = 'suppresses'
                                                         AND s.dst = e.src))) THEN
        RETURN false;
    END IF;
    IF local_stage AND EXISTS(SELECT FROM domain_programs WHERE tag_domain_id = d AND set_program IS NOT NULL) THEN
        RETURN false;
    END IF;
    WITH blocked AS MATERIALIZED (SELECT DISTINCT m.record_id, s.dst tag_id
                                  FROM program_paths s
                                           JOIN resolved_tag_mappings m
                                                ON m.tag_domain_id = d AND m.tag_id = s.src
                                  WHERE s.program_id = p
                                    AND s.kind = 'suppresses'
                                    AND s.dst = ANY (targets)
                                    AND CASE WHEN local_stage THEN m.domain_candidate ELSE m.set_candidate END),
         delta AS (SELECT m.record_id, m.tag_id, b.tag_id IS NULL AS visible
                   FROM resolved_tag_mappings m
                            LEFT JOIN blocked b USING (record_id, tag_id)
                   WHERE m.tag_domain_id = d
                     AND m.tag_id = ANY (targets)
                     AND CASE WHEN local_stage THEN m.domain_candidate ELSE m.set_candidate END
                     AND m.final_visible <> (b.tag_id IS NULL)),
         applied AS (
             UPDATE resolved_tag_mappings m SET final_visible = t.visible,
                 domain_visible = CASE WHEN local_stage THEN t.visible ELSE m.domain_visible END,
                 set_direct = CASE WHEN local_stage THEN t.visible ELSE m.set_direct END,
                 set_candidate = CASE WHEN local_stage THEN t.visible ELSE m.set_candidate END
                 FROM delta t WHERE m.tag_domain_id = d AND m.record_id = t.record_id AND m.tag_id = t.tag_id
                 RETURNING m.tag_id,CASE WHEN m.final_visible THEN 1 ELSE -1 END AS n)
    INSERT
    INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
    SELECT d, tag_id, 0, sum(n)
    FROM applied
    GROUP BY tag_id
    HAVING sum(n) <> 0
    ORDER BY tag_id
    ON CONFLICT(tag_id,tag_domain_id) DO UPDATE SET display_count=tag_counts.display_count + excluded.display_count;
    RETURN true;
END;
$$;

CREATE FUNCTION invalidate_program(d smallint, p integer, local_stage boolean, aliases integer[], sources integer[])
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
    PERFORM refresh_mapping_records(d, ids, local_stage, cardinality(aliases) > 0);
END;
$$;

CREATE FUNCTION edit_program(p integer, k text, keys integer[]) RETURNS void
    LANGUAGE plpgsql
    SET jit = off AS
$$
DECLARE
    aliases  integer[] := '{}';
    parents  integer[] := '{}';
    blockers integer[] := '{}';
    sources  integer[];
    targets  integer[];
    item     record;
BEGIN
    IF k = 'alias' THEN
        -- A historical cycle may have been broken by deleting or moving
        -- one member. Restore the remaining chain, then validate the edit.
        WITH RECURSIVE
            restored(id) AS (SELECT unnest(keys)
                             UNION
                             SELECT m.src
                             FROM restored r
                                      JOIN muted_ptr_rules m
                                           ON m.program_id = p AND m.kind = 'alias' AND m.dst = r.id),
            retired AS (
                DELETE FROM muted_ptr_rules m USING restored r
                    WHERE m.program_id = p AND m.kind = 'alias' AND m.src = r.id RETURNING m.src)
        SELECT keys || ARRAY(SELECT src FROM retired)
        INTO keys;
        aliases := compile_aliases(p, keys);
        IF cardinality(aliases) = 0 THEN RETURN; END IF;
        parents := compile_rules(p, 'parent', NULL, aliases);
        blockers := compile_rules(p, 'suppresses', NULL, aliases);
        -- Validate the final state after both kinds have been normalized.
        PERFORM validate_program(p, parents || blockers);
    ELSIF k = 'parent' THEN
        parents := compile_rules(p, k, keys, NULL);
    ELSE
        blockers := compile_rules(p, k, keys, NULL);
    END IF;

    SELECT coalesce(array_agg(DISTINCT source_id), '{}'), array_agg(DISTINCT target_id)
    INTO sources,targets
    FROM (SELECT *
          FROM compile_paths(p, 'parent', parents)
          WHERE cardinality(parents) > 0
          UNION ALL
          SELECT *
          FROM compile_paths(p, 'suppresses', blockers)
          WHERE cardinality(blockers) > 0) delta;
    IF cardinality(aliases) = 0 AND cardinality(sources) = 0 THEN RETURN; END IF;

    FOR item IN SELECT tag_domain_id AS d, local_program = p AS local_stage
                FROM domain_programs
                WHERE local_program = p
                   OR set_program = p
                ORDER BY tag_domain_id
        LOOP
            IF k = 'suppresses' THEN
                IF refresh_leaf_suppression(item.d, p, item.local_stage, targets) THEN CONTINUE; END IF;
            END IF;
            PERFORM invalidate_program(item.d, p, item.local_stage, aliases, sources);
        END LOOP;
END;
$$;

-- Selection changes compare graph outputs, including direct support even
-- where the same parent is reachable through another path.
CREATE FUNCTION select_set_program(d smallint) RETURNS void
    LANGUAGE plpgsql
    SET jit = off AS
$$
DECLARE
    before_id integer;
    after_id  integer;
    aliases   integer[];
    sources   integer[];
BEGIN
    SELECT set_program INTO before_id FROM domain_programs WHERE tag_domain_id = d FOR UPDATE;
    IF NOT FOUND THEN RETURN; END IF;
    BEGIN
        after_id := ensure_set_program(ARRAY(SELECT relationship_set_id
                                             FROM tag_relationship_set_domains
                                             WHERE tag_domain_id = d
                                             ORDER BY relationship_set_id));
    EXCEPTION
        WHEN raise_exception THEN
            RAISE EXCEPTION '% while applying sets to domain %',SQLERRM,d;
    END;
    IF before_id IS NOT DISTINCT FROM after_id THEN RETURN; END IF;
    UPDATE domain_programs SET set_program=after_id WHERE tag_domain_id = d;
    aliases := ARRAY(SELECT src
                     FROM (SELECT src, ideal FROM program_aliases WHERE program_id = before_id) a
                              FULL JOIN (SELECT src, ideal FROM program_aliases WHERE program_id = after_id) b
                                        USING (src)
                     WHERE a.ideal IS DISTINCT FROM b.ideal);
    sources := ARRAY(SELECT DISTINCT src
                     FROM (SELECT * FROM program_paths WHERE program_id = before_id) a
                              FULL JOIN (SELECT * FROM program_paths WHERE program_id = after_id) b
                                        USING (kind, src, dst)
                     WHERE a.is_direct IS DISTINCT FROM b.is_direct);
    PERFORM invalidate_program(d, after_id, false, aliases, sources);
END;
$$;

-- Serialize set definition/assignment writes only. Domain edits and file
-- imports remain independent. Graph_* has already applied direct AGE edits
-- by the time the statement-level program trigger runs.
CREATE FUNCTION lock_set_edit() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    PERFORM pg_advisory_xact_lock('tag_relationship_sets'::regclass::oid::bigint);
    RETURN NULL;
END;
$$;

CREATE FUNCTION sync_programs() RETURNS trigger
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
    edits := CASE TG_OP
                 WHEN 'INSERT' THEN 'TABLE added'
                 WHEN 'DELETE' THEN 'TABLE removed'
                 ELSE 'TABLE added UNION ALL TABLE removed' END;
    IF TG_TABLE_NAME = 'tag_relationship_set_domains' THEN
        FOR d IN EXECUTE format('SELECT DISTINCT tag_domain_id FROM (%s) x ORDER BY 1', edits)
            LOOP
                PERFORM select_set_program(d);
            END LOOP;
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
        EXECUTE format('DELETE FROM muted_ptr_rules m USING domain_programs d,removed r
            WHERE d.local_program=m.program_id AND d.tag_domain_id=r.tag_domain_id
            AND m.kind=$1 AND m.src=r.%I AND m.dst=r.%I', source.from_column, source.to_column)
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
            PERFORM edit_program(p, lower(source.edge_label), keys);
        END LOOP;
    RETURN NULL;
END;
$$;

CREATE FUNCTION release_set_programs() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    DELETE
    FROM tag_programs t
    WHERE t.set_ids @> ARRAY [OLD.relationship_set_id]
      AND NOT EXISTS(SELECT FROM domain_programs WHERE set_program = t.program_id);
    RETURN OLD;
END;
$$;
CREATE TRIGGER release_set_programs
    AFTER DELETE
    ON tag_relationship_sets
    FOR EACH ROW
EXECUTE FUNCTION release_set_programs();
CREATE TRIGGER lock_set_delete
    BEFORE DELETE
    ON tag_relationship_sets
    FOR EACH STATEMENT
EXECUTE FUNCTION lock_set_edit();

DO
$$
    DECLARE
        r record;
    BEGIN
        FOR r IN SELECT source_table, stage
                 FROM tag_graph_sources
                 UNION ALL
                 SELECT 'tag_relationship_set_domains', 'set'
            LOOP
                IF r.stage = 'set' THEN
                    EXECUTE format('CREATE TRIGGER lock_set_edit BEFORE INSERT OR UPDATE OR DELETE ON %I
                            FOR EACH STATEMENT EXECUTE FUNCTION lock_set_edit()', r.source_table);
                END IF;
                EXECUTE format('CREATE TRIGGER program_insert AFTER INSERT ON %I REFERENCING NEW TABLE AS added
                        FOR EACH STATEMENT EXECUTE FUNCTION sync_programs()', r.source_table);
                EXECUTE format('CREATE TRIGGER program_update AFTER UPDATE ON %I REFERENCING OLD TABLE AS removed NEW TABLE AS added
                        FOR EACH STATEMENT EXECUTE FUNCTION sync_programs()', r.source_table);
                EXECUTE format('CREATE TRIGGER program_delete AFTER DELETE ON %I REFERENCING OLD TABLE AS removed
                        FOR EACH STATEMENT EXECUTE FUNCTION sync_programs()', r.source_table);
            END LOOP;
    END;
$$;
