-- Publish the backfill and both trigger changes atomically.
LOCK TABLE tag_domains, tag_mappings, file_info IN SHARE ROW EXCLUSIVE MODE;
DROP VIEW file_tag_mappings;

CREATE TABLE file_tag_mappings
(
    record_id     integer  NOT NULL,
    tag_id        integer  NOT NULL,
    tag_domain_id smallint NOT NULL
) PARTITION BY LIST (tag_domain_id);

CREATE FUNCTION create_file_tag_partition(domain_id smallint) RETURNS void
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF file_tag_mappings FOR VALUES IN (%s)',
                   'file_tag_mappings_domain_' || domain_id, domain_id);
END;
$$;

SELECT create_file_tag_partition(tag_domain_id)
FROM tag_domains;

CREATE OR REPLACE FUNCTION createtagdomainpartitions() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    partition_name text := 'tag_mappings_domain_' || NEW.tag_domain_id;
BEGIN
    EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF tag_mappings FOR VALUES IN (%s)',
                   partition_name, NEW.tag_domain_id);
    PERFORM attach_mapping_triggers(quote_ident(partition_name)::regclass);
    PERFORM create_file_tag_partition(NEW.tag_domain_id);
    RETURN NEW;
END;
$$;

INSERT INTO file_tag_mappings (record_id, tag_id, tag_domain_id)
SELECT m.record_id, m.tag_id, m.tag_domain_id
FROM tag_mappings m
         JOIN file_info f USING (record_id);

ALTER TABLE file_tag_mappings
    ADD PRIMARY KEY (record_id, tag_id, tag_domain_id);
CREATE INDEX file_tag_mappings_by_tag ON file_tag_mappings (tag_id, record_id);
ANALYZE file_tag_mappings;

-- Reuse the statement triggers on the parent and each source partition.
-- Both writers lock records before reading the other source at READ COMMITTED.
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
                 INSERT INTO file_tag_mappings (record_id, tag_id, tag_domain_id)
                     SELECT record_id, tag_id, tag_domain_id FROM eligible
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

    -- Storage status alone never changes the domain input.
    IF changed_record AND TG_OP <> 'INSERT' THEN
        DELETE FROM file_tag_mappings WHERE record_id = OLD.record_id;
    END IF;
    IF changed_record AND TG_OP <> 'DELETE' THEN
        INSERT INTO file_tag_mappings (record_id, tag_id, tag_domain_id)
        SELECT record_id, tag_id, tag_domain_id
        FROM tag_mappings
        WHERE record_id = NEW.record_id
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
