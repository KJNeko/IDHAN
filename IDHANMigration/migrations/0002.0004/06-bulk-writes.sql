-- A single mapping batch should resolve each affected record once, including
-- direct writes by importers to a domain partition. Statement triggers fire
-- only on the named target, so attach them to the parent and every partition.
DROP TRIGGER sync_active_tag_mapping ON tag_mappings;
CREATE OR REPLACE FUNCTION sync_active_tag_mapping() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    -- Keep the file presence writer's locking protocol. A subsequent statement
    -- sees committed imports even if the lock had to wait at READ COMMITTED.
    IF TG_OP = 'INSERT' THEN
        PERFORM 1
        FROM records
        WHERE record_id IN (SELECT record_id FROM incoming)
        ORDER BY record_id FOR NO KEY UPDATE;
    ELSIF TG_OP = 'DELETE' THEN
        PERFORM 1
        FROM records
        WHERE record_id IN (SELECT record_id FROM outgoing)
        ORDER BY record_id FOR NO KEY UPDATE;
    ELSE
        PERFORM 1
        FROM records
        WHERE record_id IN (SELECT record_id FROM incoming UNION SELECT record_id FROM outgoing)
        ORDER BY record_id FOR NO KEY UPDATE;
    END IF;
    IF TG_OP <> 'INSERT' THEN
        DELETE
        FROM active_tag_mappings a USING outgoing o
        WHERE a.record_id = o.record_id
          AND a.tag_domain_id = o.tag_domain_id
          AND a.tag_id = o.tag_id;
    END IF;
    IF TG_OP <> 'DELETE' THEN
        INSERT INTO active_tag_mappings(record_id, tag_id, tag_domain_id)
        SELECT m.record_id, m.tag_id, m.tag_domain_id
        FROM incoming m
                 JOIN file_info f USING (record_id)
        WHERE file_is_stored(f)
        ON CONFLICT DO NOTHING;
    END IF;
    RETURN NULL;
END;
$$;

CREATE FUNCTION attach_mapping_triggers(target regclass) RETURNS void
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('CREATE OR REPLACE TRIGGER sync_active_tag_mapping AFTER INSERT ON %s
        REFERENCING NEW TABLE AS incoming FOR EACH STATEMENT EXECUTE FUNCTION sync_active_tag_mapping()', target);
    EXECUTE format('CREATE OR REPLACE TRIGGER sync_mapping_removal AFTER DELETE ON %s
        REFERENCING OLD TABLE AS outgoing FOR EACH STATEMENT EXECUTE FUNCTION sync_active_tag_mapping()', target);
    EXECUTE format('CREATE OR REPLACE TRIGGER sync_mapping_change AFTER UPDATE ON %s
        REFERENCING OLD TABLE AS outgoing NEW TABLE AS incoming
        FOR EACH STATEMENT EXECUTE FUNCTION sync_active_tag_mapping()', target);
END;
$$;
SELECT attach_mapping_triggers(relid)
FROM pg_partition_tree('tag_mappings');

CREATE OR REPLACE FUNCTION createtagdomainpartitions() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    partition_name text := 'tag_mappings_domain_' || NEW.tag_domain_id;
BEGIN
    EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF tag_mappings FOR VALUES IN (%s)',
                   partition_name, NEW.tag_domain_id);
    PERFORM attach_mapping_triggers(quote_ident(partition_name)::regclass);
    RETURN NEW;
END;
$$;
