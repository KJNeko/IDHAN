-- Domain parents are ordinary inputs here. Resolve aliases through an
-- indexed join to avoid copying the entire mapping table just for ideal_id.
CREATE VIEW set_input_mappings AS
SELECT m.tag_domain_id, m.record_id, m.tag_id, a.ideal_id
FROM domain_tag_mappings m
         LEFT JOIN flattened_set_aliases a
                   ON a.tag_domain_id = m.tag_domain_id AND a.source_tag_id = m.tag_id
WHERE NOT m.suppressed;

CREATE VIEW aliased_set_mappings AS
SELECT DISTINCT tag_domain_id, record_id, coalesce(ideal_id, tag_id) AS tag_id
FROM set_input_mappings;

CREATE TABLE set_tag_mappings
(
    tag_domain_id smallint NOT NULL,
    record_id     integer  NOT NULL,
    tag_id        integer  NOT NULL,
    suppressed    boolean  NOT NULL
) PARTITION BY LIST (tag_domain_id);

CREATE FUNCTION manage_set_results() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    IF TG_OP = 'DELETE' THEN
        DELETE FROM expanded_set_rules WHERE tag_domain_id = OLD.tag_domain_id;
        EXECUTE format('DROP TABLE %I', 'set_tag_mappings_domain_' || OLD.tag_domain_id);
    ELSE
        EXECUTE format('CREATE TABLE %I PARTITION OF set_tag_mappings FOR VALUES IN (%s)',
                       'set_tag_mappings_domain_' || NEW.tag_domain_id, NEW.tag_domain_id);
    END IF;
    RETURN NULL;
END;
$$;

CREATE TRIGGER manage_set_results
    AFTER INSERT OR DELETE
    ON tag_domains
    FOR EACH ROW
EXECUTE FUNCTION manage_set_results();

-- Only records with a blocked child require rechecking inheritance. A parent
-- survives if explicit or supplied by at least one remaining direct child.
-- The normalized dependency graph is acyclic, so each pass settles a level.
CREATE FUNCTION visible_set_tags(d smallint, explicit_ids integer[], candidates integer[])
    RETURNS integer[]
    LANGUAGE plpgsql
    STABLE AS
$$
DECLARE
    visible      integer[] := candidates;
    next_visible integer[];
BEGIN
    FOR step IN 1..cardinality(candidates) + 1
        LOOP
            next_visible := ARRAY(
                    SELECT t
                    FROM unnest(candidates) tags(t)
                    WHERE (t = ANY (explicit_ids) OR EXISTS (SELECT
                                                             FROM expanded_set_rules
                                                             WHERE tag_domain_id = d
                                                               AND kind = 'parent'
                                                               AND dst = t
                                                               AND is_direct
                                                               AND src = ANY (visible)))
                      AND NOT EXISTS (SELECT
                                      FROM expanded_set_rules
                                      WHERE tag_domain_id = d
                                        AND kind = 'suppression'
                                        AND dst = t
                                        AND src = ANY (visible))
                    ORDER BY t
                            );
            IF visible = next_visible THEN
                RETURN visible;
            END IF;
            visible := next_visible;
        END LOOP;
    RAISE EXCEPTION 'Cycle resolving sets for domain %',d;
END;
$$;

-- NULL ids requests the initial load. All later calls are record batches.
CREATE FUNCTION compute_set_results(d smallint, ids integer[])
    RETURNS TABLE
            (
                record_id  integer,
                tag_id     integer,
                suppressed boolean
            )
    LANGUAGE plpgsql
    STABLE SET jit = off SET plan_cache_mode = force_custom_plan
AS
$$
BEGIN
    -- Suppression-only sets preserve the unique domain keys. Probe only
    -- the suppressor tags instead of deduplicating every mapping again.
    IF NOT EXISTS (SELECT FROM expanded_set_rules r WHERE r.tag_domain_id = d AND r.kind = 'parent')
        AND NOT EXISTS (SELECT FROM flattened_set_aliases a WHERE a.tag_domain_id = d) THEN
        RETURN QUERY
            WITH blocked AS (SELECT DISTINCT m.record_id, s.dst tag_id
                             FROM expanded_set_rules s
                                      JOIN domain_tag_mappings m
                                           ON m.tag_domain_id = d AND m.tag_id = s.src
                             WHERE s.tag_domain_id = d
                               AND s.kind = 'suppression'
                               AND NOT m.suppressed
                               AND (ids IS NULL OR m.record_id = ANY (ids)))
            SELECT m.record_id, m.tag_id, b.record_id IS NOT NULL
            FROM domain_tag_mappings m
                     LEFT JOIN blocked b USING (record_id, tag_id)
            WHERE m.tag_domain_id = d
              AND NOT m.suppressed
              AND (ids IS NULL OR m.record_id = ANY (ids));
        RETURN;
    END IF;
    IF NOT EXISTS (SELECT FROM expanded_set_rules r WHERE r.tag_domain_id = d AND r.kind = 'suppression') THEN
        RETURN QUERY
            SELECT m.record_id, coalesce(m.ideal_id, m.tag_id), false
            FROM set_input_mappings m
            WHERE m.tag_domain_id = d
              AND (ids IS NULL OR m.record_id = ANY (ids))
            UNION
            SELECT m.record_id, p.dst, false
            FROM set_input_mappings m
                     JOIN expanded_set_rules p
                          ON p.tag_domain_id = d AND p.kind = 'parent' AND p.src = coalesce(m.ideal_id, m.tag_id)
            WHERE m.tag_domain_id = d
              AND (ids IS NULL OR m.record_id = ANY (ids));
        RETURN;
    END IF;

    RETURN QUERY
        WITH direct AS MATERIALIZED (SELECT m.record_id, coalesce(m.ideal_id, m.tag_id) tag_id
                                     FROM set_input_mappings m
                                     WHERE m.tag_domain_id = d
                                       AND (ids IS NULL OR m.record_id = ANY (ids))),
             candidates AS MATERIALIZED (TABLE direct
                                         UNION
                                         SELECT m.record_id, p.dst
                                         FROM direct m
                                                  JOIN expanded_set_rules p
                                                       ON p.tag_domain_id = d AND p.kind = 'parent' AND p.src = m.tag_id),
             blocked AS MATERIALIZED (SELECT DISTINCT m.record_id, s.dst tag_id
                                      FROM candidates m
                                               JOIN expanded_set_rules s
                                                    ON s.tag_domain_id = d AND s.kind = 'suppression' AND s.src = m.tag_id),
             recheck AS MATERIALIZED (SELECT DISTINCT b.record_id
                                      FROM blocked b
                                               JOIN candidates c USING (record_id, tag_id)
                                               JOIN expanded_set_rules p
                                                    ON p.tag_domain_id = d AND p.kind = 'parent' AND p.src = b.tag_id),
             checked AS MATERIALIZED (SELECT r.record_id, visible_set_tags(d, r.explicit_ids, c.candidate_ids) visible
                                      FROM (SELECT m.record_id, array_agg(m.tag_id) explicit_ids
                                            FROM direct m
                                                     JOIN recheck USING (record_id)
                                            GROUP BY 1) r
                                               JOIN (SELECT m.record_id,
                                                            array_agg(m.tag_id ORDER BY m.tag_id) candidate_ids
                                                     FROM candidates m
                                                              JOIN recheck USING (record_id)
                                                     GROUP BY 1) c USING (record_id))
        SELECT c.record_id,
               c.tag_id,
               CASE WHEN v.record_id IS NULL THEN b.tag_id IS NOT NULL ELSE NOT c.tag_id = ANY (v.visible) END
        FROM candidates c
                 LEFT JOIN blocked b USING (record_id, tag_id)
                 LEFT JOIN checked v USING (record_id);
END;
$$;

DO
$$
    DECLARE
        d smallint;
    BEGIN
        FOR d IN SELECT tag_domain_id FROM tag_domains
            LOOP
                EXECUTE format('CREATE TABLE %I PARTITION OF set_tag_mappings FOR VALUES IN (%s)',
                               'set_tag_mappings_domain_' || d, d);
                INSERT INTO set_tag_mappings SELECT d, r.* FROM compute_set_results(d, NULL) r;
            END LOOP;
    END;
$$;

ALTER TABLE set_tag_mappings
    ADD PRIMARY KEY (tag_domain_id, record_id, tag_id);
-- A tag prefix finds all affected records. Search fixes suppressed=false
-- and can read the matching record IDs in order from the same index.
CREATE INDEX set_results_by_tag ON set_tag_mappings (tag_id, suppressed, record_id);
ANALYZE set_tag_mappings;
