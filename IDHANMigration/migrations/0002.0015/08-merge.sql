-- An assignment racing a rule edit must either see that edit or be seen
-- by it. Acquire the set lock before graph_* locks the effective graph.
CREATE FUNCTION lock_assigned_set() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    PERFORM 1 FROM tag_graphs WHERE relationship_set_id = NEW.relationship_set_id FOR SHARE;
    RETURN NEW;
END;
$$;
CREATE TRIGGER lock_assigned_set
    BEFORE INSERT OR UPDATE
    ON tag_relationship_set_domains
    FOR EACH ROW
EXECUTE FUNCTION lock_assigned_set();

-- NULL keys means the selection changed, so compare the full rule lists.
-- A rule edit compares only touched source tags, including the old side
-- of a move. Losing one of several identical inputs leaves support intact.
CREATE FUNCTION merge_set_sources(d smallint, relation text, keys integer[])
    RETURNS void
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    conflict integer;
BEGIN
    IF relation IN ('tag_relationship_set_domains', 'tag_relationship_aliases') THEN
        SELECT source_tag_id
        INTO conflict
        FROM set_alias_sources
        WHERE tag_domain_id = d
          AND (keys IS NULL OR source_tag_id = ANY (keys))
        GROUP BY source_tag_id
        HAVING count(*) > 1
        LIMIT 1;
        IF FOUND THEN
            RAISE EXCEPTION 'Conflicting alias targets in domain % for %',d,describe_tag(conflict);
        END IF;

        MERGE INTO merged_set_aliases a
        USING (SELECT *
               FROM set_alias_sources
               WHERE tag_domain_id = d
                 AND (keys IS NULL OR source_tag_id = ANY (keys))) s
        ON a.tag_domain_id = s.tag_domain_id AND a.source_tag_id = s.source_tag_id
        WHEN MATCHED AND a.target_tag_id <> s.target_tag_id THEN
            UPDATE SET target_tag_id=s.target_tag_id
        WHEN NOT MATCHED BY TARGET THEN
            INSERT VALUES (d, s.source_tag_id, s.target_tag_id)
        WHEN NOT MATCHED BY SOURCE AND a.tag_domain_id = d
            AND (keys IS NULL OR a.source_tag_id = ANY (keys)) THEN DELETE;
    END IF;

    IF relation <> 'tag_relationship_aliases' THEN
        MERGE INTO set_rule_support a
        USING (SELECT *
               FROM resolved_set_rule_sources
               WHERE tag_domain_id = d
                 AND (keys IS NULL OR src = ANY (keys))) s
        ON (a.tag_domain_id, a.kind, a.src, a.dst) = (s.tag_domain_id, s.kind, s.src, s.dst)
        WHEN NOT MATCHED BY TARGET THEN
            INSERT VALUES (d, s.kind, s.src, s.dst, s.ideal_src, s.ideal_dst)
        WHEN NOT MATCHED BY SOURCE AND a.tag_domain_id = d
            AND (keys IS NULL OR a.src = ANY (keys)) THEN DELETE;
    END IF;
END;
$$;

CREATE FUNCTION sync_set_sources() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    edits text;
    item  record;
BEGIN
    edits := CASE TG_OP
                 WHEN 'INSERT' THEN 'TABLE added'
                 WHEN 'DELETE' THEN 'TABLE removed'
                 ELSE 'TABLE added UNION ALL TABLE removed'
        END;
    IF TG_TABLE_NAME = 'tag_relationship_set_domains' THEN
        edits := format('SELECT DISTINCT tag_domain_id,NULL::integer[] AS keys FROM (%s) e', edits);
    ELSE
        edits := format('SELECT tag_domain_id,array_agg(DISTINCT e.%I) AS keys
                         FROM (%s) e JOIN tag_relationship_set_domains USING(relationship_set_id)
                         GROUP BY tag_domain_id', TG_ARGV[0], edits);
    END IF;
    FOR item IN EXECUTE edits || ' ORDER BY tag_domain_id'
        LOOP
            IF EXISTS (SELECT FROM tag_domains WHERE tag_domain_id = item.tag_domain_id) THEN
                PERFORM merge_set_sources(item.tag_domain_id, TG_TABLE_NAME, item.keys);
            END IF;
        END LOOP;
    RETURN NULL;
END;
$$;

DO
$$
    DECLARE
        source record;
    BEGIN
        FOR source IN
            SELECT source_table, from_column
            FROM tag_graph_sources
            WHERE stage = 'set'
            UNION ALL
            SELECT 'tag_relationship_set_domains', 'tag_domain_id'
            LOOP
                EXECUTE format('CREATE TRIGGER sync_set_insert AFTER INSERT ON %I REFERENCING NEW TABLE AS added
                        FOR EACH STATEMENT EXECUTE FUNCTION sync_set_sources(%L)', source.source_table,
                               source.from_column);
                EXECUTE format('CREATE TRIGGER sync_set_delete AFTER DELETE ON %I REFERENCING OLD TABLE AS removed
                        FOR EACH STATEMENT EXECUTE FUNCTION sync_set_sources(%L)', source.source_table,
                               source.from_column);
                EXECUTE format('CREATE TRIGGER sync_set_update AFTER UPDATE ON %I
                        REFERENCING OLD TABLE AS removed NEW TABLE AS added
                        FOR EACH STATEMENT EXECUTE FUNCTION sync_set_sources(%L)', source.source_table,
                               source.from_column);
            END LOOP;
    END;
$$;
