CREATE FUNCTION refresh_tag_edges(domain SMALLINT, kind BOOLEAN DEFAULT NULL, sources INTEGER[] DEFAULT NULL)
    RETURNS VOID
    LANGUAGE plpgsql AS
$$
DECLARE
    changed INTEGER[];
BEGIN
    -- For direct edits, include other definitions with the same canonical
    -- source. Alias or membership changes can move either end of an edge.
    IF sources IS NOT NULL THEN
        SELECT array_agg(DISTINCT COALESCE(a.target_id, id))
        INTO sources
        FROM unnest(sources) id
                 LEFT JOIN active_tag_aliases a
                           ON a.tag_domain_id = domain AND a.source_id = id;
    END IF;

    WITH raw(sibling, src, dst) AS (SELECT FALSE, child_id, parent_id
                                    FROM tag_parents
                                    WHERE tag_domain_id = domain
                                      AND kind IS NOT TRUE
                                    UNION ALL
                                    SELECT TRUE, older_id, younger_id
                                    FROM tag_siblings
                                    WHERE tag_domain_id = domain
                                      AND kind IS NOT FALSE),
         canonical AS (SELECT DISTINCT sibling, COALESCE(a.target_id, src) AS src, COALESCE(b.target_id, dst) AS dst
                       FROM raw r
                                LEFT JOIN active_tag_aliases a ON a.tag_domain_id = domain AND a.source_id = r.src
                                LEFT JOIN active_tag_aliases b ON b.tag_domain_id = domain AND b.source_id = r.dst
                       WHERE sources IS NULL
                          OR COALESCE(a.target_id, src) = ANY (sources)),
         delta AS (
             MERGE INTO active_tag_edges e USING canonical c
                 ON e.tag_domain_id = domain AND e.sibling = c.sibling AND e.source_id = c.src AND e.target_id = c.dst
                 WHEN NOT MATCHED BY TARGET THEN INSERT VALUES (domain, c.sibling, c.src, c.dst)
                 WHEN NOT MATCHED BY SOURCE AND e.tag_domain_id = domain
                     AND (kind IS NULL OR e.sibling = kind) AND
                                                (sources IS NULL OR e.source_id = ANY (sources)) THEN DELETE
                     RETURNING COALESCE(NEW.source_id, OLD.source_id) AS id)
    SELECT array_agg(DISTINCT id)
    INTO changed
    FROM delta;

    PERFORM refresh_tag_paths(domain, changed);
END;
$$;
