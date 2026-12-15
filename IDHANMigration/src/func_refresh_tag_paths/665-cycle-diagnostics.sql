CREATE OR REPLACE FUNCTION refresh_tag_paths(domain SMALLINT, changed INTEGER[]) RETURNS VOID
    LANGUAGE plpgsql AS
$$
DECLARE
    roots       INTEGER[];
    cycle_start INTEGER;
BEGIN
    IF changed IS NULL THEN RETURN; END IF;

    -- Any new cycle has to traverse a changed edge. Include both kinds of
    -- dependency here, but never mix them in the stored paths.
    WITH RECURSIVE walk(root, id) AS (SELECT source_id, target_id
                                      FROM active_tag_edges
                                      WHERE tag_domain_id = domain
                                        AND source_id = ANY (changed)
                                      UNION
                                      SELECT w.root, e.target_id
                                      FROM walk w
                                               JOIN active_tag_edges e
                                                    ON e.tag_domain_id = domain AND e.source_id = w.id)
    SELECT root
    INTO cycle_start
    FROM walk
    WHERE root = id
    LIMIT 1;

    IF FOUND THEN
        RAISE EXCEPTION 'Cycle detected in effective parent or sibling relationships in domain % | %',
            domain, describe_tag_cycle(domain, cycle_start);
    END IF;

    -- Use the old closure before removing any paths. A newly connected
    -- subtree is covered by the source of its first changed edge.
    SELECT array_agg(id)
    INTO roots
    FROM (SELECT unnest(changed) AS id
          UNION
          SELECT source_id
          FROM active_tag_paths
          WHERE tag_domain_id = domain
            AND target_id = ANY (changed)) r;

    DELETE FROM active_tag_paths WHERE tag_domain_id = domain AND source_id = ANY (roots);
    WITH RECURSIVE paths(sibling, root, target, origin) AS (SELECT sibling, source_id, target_id, source_id
                                                            FROM active_tag_edges
                                                            WHERE tag_domain_id = domain
                                                              AND source_id = ANY (roots)
                                                            UNION
                                                            SELECT p.sibling,
                                                                   p.root,
                                                                   e.target_id,
                                                                   CASE WHEN p.sibling THEN p.root ELSE e.source_id END
                                                            FROM paths p
                                                                     JOIN active_tag_edges e
                                                                          ON e.tag_domain_id = domain AND
                                                                             e.source_id = p.target AND
                                                                             e.sibling = p.sibling)
    INSERT
    INTO active_tag_paths
    SELECT domain, sibling, root, target, origin
    FROM paths;
END;
$$;
