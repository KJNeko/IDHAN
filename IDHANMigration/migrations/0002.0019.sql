-- Small samples underestimate distinct records and tags on clustered mappings.
-- ALTER TABLE recurses to existing partitions. Future partitions need the
-- same targets when they are created.
CREATE FUNCTION set_mapping_statistics(target regclass) RETURNS void
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('ALTER TABLE %s
                        ALTER COLUMN record_id SET STATISTICS 1000,
                        ALTER COLUMN tag_id SET STATISTICS 1000', target);
END;
$$;

SELECT set_mapping_statistics('tag_mappings');
SELECT set_mapping_statistics('active_tag_mappings');
SELECT set_mapping_statistics('resolved_tag_mappings');

CREATE OR REPLACE FUNCTION create_resolved_partition(d smallint) RETURNS void
    LANGUAGE plpgsql AS
$$
DECLARE
    partition_name text := 'resolved_tag_mappings_domain_' || d;
BEGIN
    EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF resolved_tag_mappings FOR VALUES IN (%s)',
                   partition_name, d);
    PERFORM set_mapping_statistics(quote_ident(partition_name)::regclass);
END;
$$;

CREATE OR REPLACE FUNCTION createtagdomainpartitions() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    partition_name text := 'tag_mappings_domain_' || NEW.tag_domain_id;
    active_name    text := 'active_tag_mappings_domain_' || NEW.tag_domain_id;
    p              integer;
BEGIN
    EXECUTE format('CREATE TABLE %I PARTITION OF tag_mappings FOR VALUES IN (%s)', partition_name, NEW.tag_domain_id);
    PERFORM set_mapping_statistics(quote_ident(partition_name)::regclass);
    PERFORM attach_mapping_triggers(quote_ident(partition_name)::regclass);
    EXECUTE format('CREATE TABLE %I PARTITION OF active_tag_mappings FOR VALUES IN (%s)
                    WITH (fillfactor=80)', active_name, NEW.tag_domain_id);
    PERFORM set_mapping_statistics(quote_ident(active_name)::regclass);
    PERFORM create_resolved_partition(NEW.tag_domain_id);
    INSERT INTO tag_programs(domain_id) VALUES (NEW.tag_domain_id) RETURNING program_id INTO p;
    INSERT INTO domain_programs(tag_domain_id, local_program) VALUES (NEW.tag_domain_id, p);
    RETURN NEW;
END;
$$;

ALTER TABLE hamming_distance
    ALTER COLUMN left_id SET STATISTICS 1000,
    ALTER COLUMN right_id SET STATISTICS 1000;
ALTER TABLE urls
    ALTER COLUMN url_domain_id SET STATISTICS 1000;
ALTER TABLE url_mappings
    ALTER COLUMN url_id SET STATISTICS 1000;
ALTER TABLE session_urls_status
    ALTER COLUMN parent_id SET STATISTICS 1000;

-- Updating targets alone leaves existing estimates in place until the next ANALYZE.
ANALYZE resolved_tag_mappings (record_id, tag_id);
ANALYZE active_tag_mappings (record_id, tag_id);
ANALYZE tag_mappings (record_id, tag_id);
ANALYZE hamming_distance (left_id, right_id);
ANALYZE urls (url_domain_id);
ANALYZE url_mappings (url_id);
ANALYZE session_urls_status (parent_id);
