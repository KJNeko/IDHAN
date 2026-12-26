-- Recompute support within each touched record. Compare both directions so
-- unchanged keys keep their existing heap rows and index entries.
CREATE FUNCTION refresh_domain_results(d smallint, records integer[]) RETURNS void
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    batch integer[];
BEGIN
    IF coalesce(cardinality(records), 0) = 0 THEN
        RETURN;
    END IF;
    FOR i IN 1..cardinality(records) BY 1000
        LOOP
            batch := records[i:i + 999];
            WITH desired AS MATERIALIZED (SELECT *
                                          FROM compute_domain_results(d, batch)),
                 previous AS MATERIALIZED (SELECT record_id, tag_id, suppressed
                                           FROM domain_tag_mappings
                                           WHERE tag_domain_id = d
                                             AND record_id = ANY (batch)),
                 obsolete AS (
                     DELETE FROM domain_tag_mappings m
                         USING (SELECT record_id, tag_id
                                FROM previous
                                EXCEPT
                                SELECT record_id, tag_id
                                FROM desired) gone
                         WHERE m.tag_domain_id = d AND m.record_id = gone.record_id AND m.tag_id = gone.tag_id)
            INSERT
            INTO domain_tag_mappings (tag_domain_id, record_id, tag_id, suppressed)
            SELECT d, w.*
            FROM (TABLE desired EXCEPT TABLE previous) w
            ON CONFLICT (tag_domain_id,record_id,tag_id) DO UPDATE SET suppressed=excluded.suppressed;
        END LOOP;
END;
$$;

-- All cache writes target the partitioned parent, including writes that
-- originated on an individual raw mapping partition. Upstream triggers hold
-- the record and domain locks. Alias updates only change ideal_id.
CREATE FUNCTION sync_domain_result_records() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    item record;
BEGIN
    FOR item IN
        SELECT tag_domain_id, array_agg(DISTINCT record_id ORDER BY record_id) ids
        FROM changed
        GROUP BY tag_domain_id
        ORDER BY tag_domain_id
        LOOP
            IF EXISTS (SELECT FROM tag_domains WHERE tag_domain_id = item.tag_domain_id) THEN
                PERFORM refresh_domain_results(item.tag_domain_id, item.ids);
            END IF;
        END LOOP;
    RETURN NULL;
END;
$$;

CREATE TRIGGER result_mapping_insert
    AFTER INSERT
    ON file_tag_mappings
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_domain_result_records();
CREATE TRIGGER result_mapping_update
    AFTER UPDATE
    ON file_tag_mappings
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_domain_result_records();
CREATE TRIGGER result_mapping_delete
    AFTER DELETE
    ON file_tag_mappings
    REFERENCING OLD TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_domain_result_records();

-- Run after mute_rule_* so newly muted and restored edges participate.
-- The previous results include every inherited candidate, even suppressed
-- ones. A changed rule cannot affect a record lacking all changed sources.
CREATE FUNCTION sync_domain_result_rules() RETURNS trigger
    LANGUAGE plpgsql
    SET jit = off SET plan_cache_mode = force_custom_plan AS
$$
DECLARE
    d               smallint;
    sources         integer[];
    targets         integer[];
    parents_changed boolean;
    ids             integer[];
BEGIN
    FOR d IN SELECT DISTINCT tag_domain_id FROM changed ORDER BY tag_domain_id
        LOOP
            IF NOT EXISTS (SELECT FROM tag_domains WHERE tag_domain_id = d) THEN
                CONTINUE;
            END IF;
            SELECT array_agg(DISTINCT src), array_agg(DISTINCT dst), bool_or(kind = 'parent')
            INTO sources,targets,parents_changed
            FROM expand_domain_rules(d);
            IF sources IS NULL THEN
                CONTINUE;
            END IF;

            -- If no suppressible child supplies parents, the candidate set is
            -- unchanged. Transitive suppression already includes every blocker,
            -- so only flags for changed destinations can differ.
            IF NOT parents_changed AND NOT EXISTS (SELECT
                                                   FROM expanded_domain_rules p
                                                   WHERE p.tag_domain_id = d
                                                     AND p.kind = 'parent'
                                                     AND (p.src = ANY (targets) OR EXISTS (SELECT
                                                                                           FROM expanded_domain_rules s
                                                                                           WHERE s.tag_domain_id = d
                                                                                             AND s.kind = 'suppression'
                                                                                             AND s.dst = p.src))) THEN
                WITH blocked AS MATERIALIZED (SELECT DISTINCT m.record_id, s.dst tag_id
                                              FROM expanded_domain_rules s
                                                       JOIN domain_tag_mappings m
                                                            ON m.tag_domain_id = d AND m.tag_id = s.src
                                              WHERE s.tag_domain_id = d
                                                AND s.kind = 'suppression'
                                                AND s.dst = ANY (targets)),
                     delta AS (SELECT t.record_id, t.tag_id, b.record_id IS NOT NULL AS suppressed
                               FROM domain_tag_mappings t
                                        LEFT JOIN blocked b USING (record_id, tag_id)
                               WHERE t.tag_domain_id = d
                                 AND t.tag_id = ANY (targets)
                                 AND t.suppressed <> (b.record_id IS NOT NULL))
                UPDATE domain_tag_mappings m
                SET suppressed=c.suppressed
                FROM delta c
                WHERE m.tag_domain_id = d
                  AND m.record_id = c.record_id
                  AND m.tag_id = c.tag_id;
            ELSE
                SELECT array_agg(DISTINCT record_id ORDER BY record_id)
                INTO ids
                FROM domain_tag_mappings
                WHERE tag_domain_id = d
                  AND tag_id = ANY (sources);
                PERFORM refresh_domain_results(d, ids);
            END IF;
        END LOOP;
    RETURN NULL;
END;
$$;

-- Moving a raw rule uses a delete and insert. In-place support updates
-- only renormalize endpoints within the same domain.
CREATE TRIGGER result_rule_insert
    AFTER INSERT
    ON domain_rule_support
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_domain_result_rules();
CREATE TRIGGER result_rule_update
    AFTER UPDATE
    ON domain_rule_support
    REFERENCING NEW TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_domain_result_rules();
CREATE TRIGGER result_rule_delete
    AFTER DELETE
    ON domain_rule_support
    REFERENCING OLD TABLE AS changed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_domain_result_rules();
