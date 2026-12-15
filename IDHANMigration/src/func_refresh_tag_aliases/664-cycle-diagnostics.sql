CREATE OR REPLACE FUNCTION refresh_tag_aliases(domain SMALLINT, sources INTEGER[]) RETURNS VOID
    LANGUAGE plpgsql AS
$$
DECLARE
    affected   INTEGER[];
    unresolved INTEGER;
BEGIN
    -- NULL means subscriptions changed or this is the initial backfill.
    IF sources IS NULL THEN
        SELECT array_agg(id)
        INTO sources
        FROM (SELECT aliased_id AS id
              FROM tag_aliases
              WHERE tag_domain_id = domain
              UNION
              SELECT source_id
              FROM active_tag_aliases
              WHERE tag_domain_id = domain) ids;
    END IF;
    IF sources IS NULL THEN RETURN; END IF;

    IF EXISTS (SELECT
               FROM tag_aliases
               WHERE tag_domain_id = domain
                 AND aliased_id = ANY (sources)
               GROUP BY aliased_id
               HAVING COUNT(*) > 1) THEN
        RAISE EXCEPTION 'Conflicting alias targets in tag domain %', domain;
    END IF;

    -- Apply only the direct changes. A deletion leaves the former source as
    -- the terminal tag for its incoming links.
    MERGE INTO active_tag_aliases a
    USING (SELECT aliased_id, alias_id
           FROM tag_aliases
           WHERE tag_domain_id = domain
             AND aliased_id = ANY (sources)) e
    ON a.tag_domain_id = domain AND a.source_id = e.aliased_id
    WHEN MATCHED AND a.direct_id <> e.alias_id THEN
        UPDATE SET direct_id = e.alias_id
    WHEN NOT MATCHED BY TARGET THEN
        INSERT VALUES (domain, e.aliased_id, e.alias_id, e.alias_id)
    WHEN NOT MATCHED BY SOURCE AND a.tag_domain_id = domain AND a.source_id = ANY (sources) THEN DELETE;

    WITH RECURSIVE incoming(id) AS (SELECT unnest(sources)
                                    UNION
                                    SELECT a.source_id
                                    FROM incoming i
                                             JOIN active_tag_aliases a
                                                  ON a.tag_domain_id = domain AND a.direct_id = i.id)
    SELECT array_agg(id)
    INTO affected
    FROM incoming;

    -- Walk backwards from terminals. Every affected alias must have exactly
    -- one terminal, including when several edited chains meet in this batch.
    WITH RECURSIVE
        resolved_aliases(id, terminal) AS (SELECT a.source_id, COALESCE(t.target_id, a.direct_id)
                                           FROM active_tag_aliases a
                                                    LEFT JOIN active_tag_aliases t
                                                              ON t.tag_domain_id = domain AND t.source_id = a.direct_id
                                           WHERE a.tag_domain_id = domain
                                             AND a.source_id = ANY (affected)
                                             AND (t.source_id IS NULL OR NOT t.source_id = ANY (affected))
                                           UNION ALL
                                           SELECT a.source_id, r.terminal
                                           FROM resolved_aliases r
                                                    JOIN active_tag_aliases a
                                                         ON a.tag_domain_id = domain AND a.direct_id = r.id),
        changed AS (
            UPDATE active_tag_aliases a SET target_id = r.terminal
                FROM resolved_aliases r
                WHERE a.tag_domain_id = domain AND a.source_id = r.id AND a.target_id <> r.terminal)
    SELECT a.source_id
    INTO unresolved
    FROM active_tag_aliases a
    WHERE a.tag_domain_id = domain
      AND a.source_id = ANY (affected)
      AND NOT EXISTS (SELECT FROM resolved_aliases r WHERE r.id = a.source_id)
    LIMIT 1;

    IF FOUND THEN
        RAISE EXCEPTION 'Cycle detected in tag aliases in domain % | %',
            domain, tag_cycle_alias_chain(domain, unresolved);
    END IF;
END;
$$;
