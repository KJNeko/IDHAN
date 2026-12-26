-- Keep explicit support for each tag even when several resolve to one ideal.
LOCK TABLE tag_domains, tag_domain_aliases, tag_mappings, file_info IN SHARE ROW EXCLUSIVE MODE;
ALTER TABLE file_tag_mappings
    ADD COLUMN ideal_id integer
        CHECK (ideal_id IS NULL OR ideal_id <> tag_id);

DO
$$
    DECLARE
        d smallint;
    BEGIN
        FOR d IN SELECT DISTINCT tag_domain_id FROM flattened_tag_aliases
            LOOP
                UPDATE file_tag_mappings m
                SET ideal_id = a.ideal_id
                FROM flattened_tag_aliases a
                WHERE m.tag_domain_id = d
                  AND a.tag_domain_id = d
                  AND m.tag_id = a.source_tag_id;
            END LOOP;
    END;
$$;

CREATE OR REPLACE FUNCTION create_file_tag_partition(domain_id smallint) RETURNS void
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF file_tag_mappings FOR VALUES IN (%s)
                    WITH (fillfactor = 80)', 'file_tag_mappings_domain_' || domain_id, domain_id);
END;
$$;

-- Alias edits change only ideal_id. Keep that column out of indexes and
-- reserve page space for PostgreSQL heap-only tuple updates. Pack existing
-- rows in record order so a popular tag is spread across many pages.
DO
$$
    DECLARE
        part record;
    BEGIN
        FOR part IN
            SELECT p.relid, i.relname AS key_name
            FROM pg_partition_tree('file_tag_mappings') p
                     JOIN pg_index k ON k.indrelid = p.relid AND k.indisprimary
                     JOIN pg_class i ON i.oid = k.indexrelid
            WHERE p.isleaf
            LOOP
                EXECUTE format('ALTER TABLE %s SET (fillfactor = 80)', part.relid);
                EXECUTE format('CLUSTER %s USING %I', part.relid, part.key_name);
            END LOOP;
    END;
$$;
ANALYZE file_tag_mappings;

-- Input for domain inheritance. Deduplicate after resolving local aliases only.
CREATE VIEW aliased_tag_mappings AS
SELECT DISTINCT tag_domain_id, record_id, coalesce(ideal_id, tag_id) AS tag_id
FROM file_tag_mappings;

-- Flattening emits only changed keys. Its upsert never changes the source key.
-- Process each domain independently so the tag index in its partition suffices.
CREATE FUNCTION apply_domain_alias_changes() RETURNS trigger
    LANGUAGE plpgsql
    SET jit = off AS
$$
DECLARE
    d smallint;
BEGIN
    FOR d IN SELECT DISTINCT tag_domain_id FROM changed
        LOOP
            UPDATE file_tag_mappings m
            SET ideal_id = CASE WHEN TG_OP = 'DELETE' THEN NULL ELSE c.ideal_id END
            FROM changed c
            WHERE c.tag_domain_id = d
              AND m.tag_domain_id = d
              AND m.tag_id = c.source_tag_id;
        END LOOP;
    RETURN NULL;
END;
$$;

CREATE TRIGGER apply_domain_alias_insert
    AFTER INSERT
    ON flattened_tag_aliases
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION apply_domain_alias_changes();
CREATE TRIGGER apply_domain_alias_update
    AFTER UPDATE
    ON flattened_tag_aliases
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION apply_domain_alias_changes();
CREATE TRIGGER apply_domain_alias_delete
    AFTER DELETE
    ON flattened_tag_aliases
    REFERENCING OLD TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION apply_domain_alias_changes();

-- Lock the domain graphs before touching mappings, in the same order as
-- sync_tag_graphs. Read the committed aliases in the next statement.
CREATE OR REPLACE FUNCTION sync_active_tag_mapping() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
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

    IF TG_OP = 'INSERT' THEN
        PERFORM 1
        FROM tag_graphs
        WHERE stage = 'domain'
          AND tag_domain_id IN (SELECT tag_domain_id FROM incoming)
        ORDER BY graph_id FOR SHARE;
    ELSIF TG_OP = 'DELETE' THEN
        PERFORM 1
        FROM tag_graphs
        WHERE stage = 'domain'
          AND tag_domain_id IN (SELECT tag_domain_id FROM outgoing)
        ORDER BY graph_id FOR SHARE;
    ELSE
        PERFORM 1
        FROM tag_graphs
        WHERE stage = 'domain'
          AND tag_domain_id IN
              (SELECT tag_domain_id FROM incoming UNION SELECT tag_domain_id FROM outgoing)
        ORDER BY graph_id FOR SHARE;
    END IF;

    IF TG_OP <> 'INSERT' THEN
        DELETE
        FROM file_tag_mappings a USING outgoing o
        WHERE a.record_id = o.record_id
          AND a.tag_domain_id = o.tag_domain_id
          AND a.tag_id = o.tag_id;
        DELETE
        FROM active_tag_mappings a USING outgoing o
        WHERE a.record_id = o.record_id
          AND a.tag_domain_id = o.tag_domain_id
          AND a.tag_id = o.tag_id;
    END IF;

    IF TG_OP <> 'DELETE' THEN
        WITH eligible AS MATERIALIZED (SELECT m.record_id, m.tag_id, m.tag_domain_id, file_is_stored(f) AS stored
                                       FROM incoming m
                                                JOIN file_info f USING (record_id)),
             cached AS (
                 INSERT INTO file_tag_mappings (record_id, tag_id, tag_domain_id, ideal_id)
                     SELECT m.record_id, m.tag_id, m.tag_domain_id, a.ideal_id
                     FROM eligible m
                              LEFT JOIN flattened_tag_aliases a
                                        ON a.tag_domain_id = m.tag_domain_id AND a.source_tag_id = m.tag_id
                     ON CONFLICT DO NOTHING)
        INSERT
        INTO active_tag_mappings (record_id, tag_id, tag_domain_id)
        SELECT record_id, tag_id, tag_domain_id
        FROM eligible
        WHERE stored
        ON CONFLICT DO NOTHING;
    END IF;
    RETURN NULL;
END;
$$;

CREATE OR REPLACE FUNCTION sync_active_file_mappings() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    changed_record boolean := OLD.record_id IS DISTINCT FROM NEW.record_id;
BEGIN
    IF NOT changed_record AND file_is_stored(OLD) = file_is_stored(NEW) THEN
        RETURN NULL;
    END IF;

    PERFORM 1
    FROM records
    WHERE record_id IN (OLD.record_id, NEW.record_id)
    ORDER BY record_id FOR NO KEY UPDATE;

    IF changed_record THEN
        PERFORM 1
        FROM tag_graphs
        WHERE stage = 'domain'
          AND
            tag_domain_id IN (SELECT tag_domain_id FROM tag_mappings WHERE record_id IN (OLD.record_id, NEW.record_id))
        ORDER BY graph_id FOR SHARE;
    END IF;

    -- Storage status alone never changes the domain input.
    IF changed_record AND TG_OP <> 'INSERT' THEN
        DELETE FROM file_tag_mappings WHERE record_id = OLD.record_id;
    END IF;
    IF changed_record AND TG_OP <> 'DELETE' THEN
        INSERT INTO file_tag_mappings (record_id, tag_id, tag_domain_id, ideal_id)
        SELECT m.record_id, m.tag_id, m.tag_domain_id, a.ideal_id
        FROM tag_mappings m
                 LEFT JOIN flattened_tag_aliases a
                           ON a.tag_domain_id = m.tag_domain_id AND a.source_tag_id = m.tag_id
        WHERE m.record_id = NEW.record_id
        ON CONFLICT DO NOTHING;
    END IF;

    IF TG_OP <> 'INSERT' AND file_is_stored(OLD) THEN
        DELETE FROM active_tag_mappings WHERE record_id = OLD.record_id;
    END IF;
    IF TG_OP <> 'DELETE' AND file_is_stored(NEW) THEN
        INSERT INTO active_tag_mappings (record_id, tag_id, tag_domain_id)
        SELECT record_id, tag_id, tag_domain_id
        FROM file_tag_mappings
        WHERE record_id = NEW.record_id
        ON CONFLICT DO NOTHING;
    END IF;
    RETURN NULL;
END;
$$;
