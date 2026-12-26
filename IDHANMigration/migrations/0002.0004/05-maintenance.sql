-- Aggregate changes per key, and acquire count rows in the same order for
-- concurrent file imports. Never publish a zero-use key.
CREATE FUNCTION sync_mapping_counts() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    stored boolean := TG_TABLE_NAME = 'active_tag_mappings';
    delta  bigint  := CASE WHEN TG_OP = 'INSERT' THEN 1 ELSE -1 END;
BEGIN
    INSERT INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
    SELECT tag_domain_id,
           tag_id,
           CASE WHEN stored THEN count(*) * delta ELSE 0 END,
           CASE WHEN stored THEN 0 ELSE count(*) * delta END
    FROM changed
             JOIN tag_domains USING (tag_domain_id)
    GROUP BY tag_domain_id, tag_id
    ORDER BY tag_id, tag_domain_id
    ON CONFLICT (tag_id,tag_domain_id) DO UPDATE
        SET storage_count = tag_counts.storage_count + excluded.storage_count,
            display_count = tag_counts.display_count + excluded.display_count;
    IF TG_OP = 'DELETE' THEN
        DELETE
        FROM tag_counts c USING changed m
        WHERE c.tag_id = m.tag_id
          AND c.tag_domain_id = m.tag_domain_id
          AND c.storage_count = 0
          AND c.display_count = 0;
    END IF;
    RETURN NULL;
END;
$$;

CREATE TRIGGER stored_count_inserts
    AFTER INSERT
    ON active_tag_mappings
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_mapping_counts();
CREATE TRIGGER stored_count_deletes
    AFTER DELETE
    ON active_tag_mappings
    REFERENCING OLD TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_mapping_counts();
CREATE TRIGGER count_resolved_inserts
    AFTER INSERT
    ON resolved_tag_mappings
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_mapping_counts();
CREATE TRIGGER count_resolved_deletes
    AFTER DELETE
    ON resolved_tag_mappings
    REFERENCING OLD TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_mapping_counts();

CREATE FUNCTION resolve_mapping_changes() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    batch record;
BEGIN
    FOR batch IN SELECT tag_domain_id, array_agg(DISTINCT record_id) ids
                 FROM changed
                          JOIN tag_domains USING (tag_domain_id)
                 GROUP BY tag_domain_id
                 ORDER BY tag_domain_id
        LOOP
            PERFORM refresh_resolved_records(batch.tag_domain_id, batch.ids);
        END LOOP;
    RETURN NULL;
END;
$$;
CREATE TRIGGER resolve_inserts
    AFTER INSERT
    ON active_tag_mappings
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION resolve_mapping_changes();
CREATE TRIGGER resolve_deletes
    AFTER DELETE
    ON active_tag_mappings
    REFERENCING OLD TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION resolve_mapping_changes();

-- Revisions double as a durable, coalescing queue. Failed revisions wait for
-- an edit or a manual retry instead of starving unrelated domains.

CREATE FUNCTION schedule_tag_merge() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    -- Bound synchronous work by the actual domain size. Both probes stop
    -- after finding the first row over the budget.
    IF NOT EXISTS (SELECT FROM active_tag_mappings WHERE tag_domain_id = NEW.tag_domain_id OFFSET 10000)
        AND NOT EXISTS (SELECT
                        FROM (SELECT
                              FROM tag_domain_aliases
                              WHERE tag_domain_id = NEW.tag_domain_id
                              UNION ALL
                              SELECT
                              FROM tag_domain_parents
                              WHERE tag_domain_id = NEW.tag_domain_id
                              UNION ALL
                              SELECT
                              FROM tag_domain_siblings
                              WHERE tag_domain_id = NEW.tag_domain_id
                              UNION ALL
                              SELECT
                              FROM tag_relationship_set_domains
                                       JOIN tag_relationship_aliases USING (relationship_set_id)
                              WHERE tag_domain_id = NEW.tag_domain_id
                              UNION ALL
                              SELECT
                              FROM tag_relationship_set_domains
                                       JOIN tag_relationship_parents USING (relationship_set_id)
                              WHERE tag_domain_id = NEW.tag_domain_id
                              UNION ALL
                              SELECT
                              FROM tag_relationship_set_domains
                                       JOIN tag_relationship_siblings USING (relationship_set_id)
                              WHERE tag_domain_id = NEW.tag_domain_id) rules
                        OFFSET 5000) THEN
        PERFORM rebuild_effective_tag_graph(NEW.tag_domain_id);
    END IF;
    RETURN NULL;
END;
$$;
CREATE TRIGGER schedule_tag_merge
    AFTER UPDATE OF revision
    ON tag_graphs
    FOR EACH ROW
    WHEN (NEW.stage = 'effective' AND NEW.revision <> OLD.revision)
EXECUTE FUNCTION schedule_tag_merge();

CREATE FUNCTION rebuild_next_tag_graph() RETURNS text
    LANGUAGE plpgsql AS
$$
DECLARE
    g tag_graphs;
BEGIN
    SELECT *
    INTO g
    FROM tag_graphs
    WHERE stage = 'effective'
      AND built_revision IS DISTINCT FROM revision
      AND failed_revision IS DISTINCT FROM revision
    ORDER BY tag_domain_id
    LIMIT 1 FOR UPDATE SKIP LOCKED;
    IF NOT FOUND THEN
        RETURN 'idle';
    END IF;
    BEGIN
        PERFORM rebuild_effective_tag_graph(g.tag_domain_id);
        RETURN 'rebuilt';
    EXCEPTION
        WHEN OTHERS THEN
            UPDATE tag_graphs SET failed_revision=g.revision, merge_error=SQLERRM WHERE graph_id = g.graph_id;
            RETURN format('Failed domain %s revision %s: %s', g.tag_domain_id, g.revision, SQLERRM);
    END;
END;
$$;

CREATE FUNCTION invalidate_cycle_policy() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    UPDATE tag_graphs SET revision=revision + 1 WHERE tag_domain_id = NEW.tag_domain_id AND stage = 'effective';
    RETURN NEW;
END;
$$;
CREATE TRIGGER invalidate_cycle_policy
    AFTER UPDATE OF mute_tag_cycles
    ON tag_domains
    FOR EACH ROW
    WHEN (OLD.mute_tag_cycles <> NEW.mute_tag_cycles)
EXECUTE FUNCTION invalidate_cycle_policy();
