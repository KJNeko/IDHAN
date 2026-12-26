-- Reuse the already populated file_info projection, including its nullable
-- domain ideal and fillfactor. Do not rewrite raw tag_mappings.
DROP VIEW active_tag_mappings_final;
DROP TABLE active_tag_mappings,resolved_tag_mappings;
DROP TRIGGER result_mapping_insert ON file_tag_mappings;
DROP TRIGGER result_mapping_delete ON file_tag_mappings;
DROP TRIGGER result_mapping_update ON file_tag_mappings;
ALTER TABLE file_tag_mappings
    RENAME TO active_tag_mappings;
ALTER TABLE active_tag_mappings
    RENAME CONSTRAINT file_tag_mappings_pkey TO active_tag_mappings_pkey;
-- Partition pruning does not remove the domain predicate. Cover it so
-- even a single-domain search can return IDs without visiting the heap.
DROP INDEX file_tag_mappings_by_tag;
CREATE INDEX active_tag_mappings_by_tag ON active_tag_mappings (tag_id, record_id) INCLUDE (tag_domain_id);

CREATE TABLE resolved_tag_mappings
(
    record_id        integer  NOT NULL,
    tag_id           integer  NOT NULL,
    tag_domain_id    smallint NOT NULL,
    domain_direct    boolean  NOT NULL,
    domain_candidate boolean  NOT NULL,
    domain_visible   boolean  NOT NULL,
    set_direct       boolean  NOT NULL,
    set_candidate    boolean  NOT NULL,
    final_visible    boolean  NOT NULL,
    CHECK (domain_candidate OR set_candidate),
    CHECK (domain_candidate OR NOT (domain_direct OR domain_visible)),
    CHECK (set_candidate OR NOT (set_direct OR final_visible))
) PARTITION BY LIST (tag_domain_id);

-- Both legacy candidate projections are available during the upgrade. The
-- set stage is an identity on its inputs when there are no set aliases.
DO
$$
    DECLARE
        d           smallint;
        has_aliases boolean;
    BEGIN
        FOR d IN SELECT tag_domain_id FROM tag_domains
            LOOP
                EXECUTE format('ALTER TABLE %I RENAME TO %I', 'file_tag_mappings_domain_' || d,
                               'active_tag_mappings_domain_' || d);
                PERFORM create_resolved_partition(d);
                SELECT EXISTS(SELECT FROM flattened_set_aliases WHERE tag_domain_id = d) INTO has_aliases;
                INSERT INTO resolved_tag_mappings
                SELECT record_id,
                       tag_id,
                       d,
                       a.tag_id IS NOT NULL,
                       l.tag_id IS NOT NULL,
                       l.suppressed IS FALSE,
                       CASE WHEN has_aliases THEN b.tag_id IS NOT NULL ELSE l.suppressed IS FALSE END,
                       s.tag_id IS NOT NULL,
                       s.suppressed IS FALSE
                FROM (SELECT * FROM domain_tag_mappings WHERE tag_domain_id = d) l
                         FULL JOIN (SELECT * FROM set_tag_mappings WHERE tag_domain_id = d) s USING (record_id, tag_id)
                         LEFT JOIN (SELECT * FROM aliased_tag_mappings WHERE tag_domain_id = d) a
                                   USING (record_id, tag_id)
                         LEFT JOIN (SELECT * FROM aliased_set_mappings WHERE tag_domain_id = d AND has_aliases) b
                                   USING (record_id, tag_id);
            END LOOP;
    END;
$$;
ALTER TABLE resolved_tag_mappings
    ADD PRIMARY KEY (tag_domain_id, record_id, tag_id);
CREATE INDEX resolved_by_tag ON resolved_tag_mappings (tag_id, final_visible, record_id) INCLUDE (tag_domain_id);
ANALYZE active_tag_mappings;
ANALYZE resolved_tag_mappings;

CREATE VIEW active_tag_mappings_final AS
SELECT record_id, tag_id, tag_domain_id
FROM resolved_tag_mappings
WHERE final_visible;

DROP VIEW aliased_set_mappings,set_input_mappings;
DROP TABLE domain_tag_mappings,set_tag_mappings;
CREATE VIEW domain_tag_mappings AS
SELECT tag_domain_id, record_id, tag_id, NOT domain_visible AS suppressed
FROM resolved_tag_mappings
WHERE domain_candidate;
CREATE VIEW set_tag_mappings AS
SELECT tag_domain_id, record_id, tag_id, NOT final_visible AS suppressed
FROM resolved_tag_mappings
WHERE set_candidate;

TRUNCATE tag_counts;
INSERT INTO tag_counts(tag_domain_id, tag_id, storage_count, display_count)
SELECT tag_domain_id, tag_id, coalesce(n, 0), coalesce(m, 0)
FROM (SELECT tag_domain_id, tag_id, count(*) n FROM active_tag_mappings GROUP BY 1, 2) a
         FULL JOIN (SELECT tag_domain_id, tag_id, count(*) m FROM active_tag_mappings_final GROUP BY 1, 2) b
                   USING (tag_domain_id, tag_id);
ANALYZE tag_counts;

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

CREATE OR REPLACE FUNCTION createtagdomainpartitions() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    partition_name text := 'tag_mappings_domain_' || NEW.tag_domain_id;
    p              integer;
BEGIN
    EXECUTE format('CREATE TABLE %I PARTITION OF tag_mappings FOR VALUES IN (%s)', partition_name, NEW.tag_domain_id);
    PERFORM attach_mapping_triggers(quote_ident(partition_name)::regclass);
    EXECUTE format('CREATE TABLE %I PARTITION OF active_tag_mappings FOR VALUES IN (%s)
                    WITH (fillfactor=80)', 'active_tag_mappings_domain_' || NEW.tag_domain_id, NEW.tag_domain_id);
    PERFORM create_resolved_partition(NEW.tag_domain_id);
    INSERT INTO tag_programs(domain_id) VALUES (NEW.tag_domain_id) RETURNING program_id INTO p;
    INSERT INTO domain_programs(tag_domain_id, local_program) VALUES (NEW.tag_domain_id, p);
    RETURN NEW;
END;
$$;

CREATE FUNCTION release_domain_results() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('DROP TABLE %I', 'resolved_tag_mappings_domain_' || OLD.tag_domain_id);
    EXECUTE format('DROP TABLE %I', 'active_tag_mappings_domain_' || OLD.tag_domain_id);
    RETURN OLD;
END;
$$;
CREATE TRIGGER release_domain_results
    AFTER DELETE
    ON tag_domains
    FOR EACH ROW
EXECUTE FUNCTION release_domain_results();
