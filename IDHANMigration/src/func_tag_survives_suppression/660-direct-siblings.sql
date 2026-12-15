-- When neither the candidate nor its seniors can be inherited, a simple
-- indexed check suffices. If a senior is hidden by its own senior, the
-- transitive sibling path already makes that tag a senior of this candidate.
CREATE OR REPLACE FUNCTION tag_survives_suppression(record INTEGER, domain SMALLINT, tag INTEGER)
    RETURNS BOOLEAN
    LANGUAGE plpgsql
    STABLE STRICT COST 20 SET jit = off AS
$$
BEGIN
    IF EXISTS (SELECT
               FROM active_tag_paths p
               WHERE p.tag_domain_id = $2
                 AND NOT p.sibling
                 AND p.target_id = $3)
        OR EXISTS (SELECT
                   FROM active_tag_paths s
                            JOIN active_tag_paths p
                                 ON p.tag_domain_id = s.tag_domain_id AND p.target_id = s.source_id
                   WHERE s.tag_domain_id = $2
                     AND s.sibling
                     AND s.target_id = $3
                     AND NOT p.sibling)
    THEN
        RETURN EXISTS (SELECT
                       FROM resolved_sibling_mappings r
                       WHERE r.record_id = $1
                         AND r.tag_domain_id = $2
                         AND r.tag_id = $3);
    END IF;

    RETURN NOT EXISTS (SELECT
                       FROM active_tag_paths s
                       WHERE s.tag_domain_id = $2
                         AND s.sibling
                         AND s.target_id = $3
                         AND (EXISTS (SELECT
                                      FROM present_tag_mappings m
                                      WHERE m.record_id = $1
                                        AND m.tag_domain_id = $2
                                        AND m.tag_id = s.source_id)
                           OR EXISTS (SELECT
                                      FROM active_tag_aliases a
                                               JOIN present_tag_mappings m
                                                    ON m.tag_domain_id = a.tag_domain_id AND m.tag_id = a.source_id
                                      WHERE m.record_id = $1
                                        AND a.tag_domain_id = $2
                                        AND a.target_id = s.source_id)));
END;
$$;
