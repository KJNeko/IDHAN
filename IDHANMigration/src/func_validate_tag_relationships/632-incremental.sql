CREATE OR REPLACE FUNCTION validate_tag_relationships() RETURNS TRIGGER
    LANGUAGE plpgsql
    SET jit = off AS
$$
DECLARE
    changes TEXT;
    domains SMALLINT[];
    domain  SMALLINT;
    sources INTEGER[];
    sets    INTEGER[];
BEGIN
    -- Read both sides of an UPDATE, including set moves and alias retargets.
    changes := CASE TG_OP
                   WHEN 'INSERT' THEN 'SELECT * FROM new_rows'
                   WHEN 'DELETE' THEN 'SELECT * FROM old_rows'
                   ELSE 'SELECT * FROM old_rows UNION ALL SELECT * FROM new_rows'
        END;

    IF TG_TABLE_NAME IN ('tag_relationship_sets', 'tag_relationship_set_domains') THEN
        EXECUTE format('SELECT array_agg(DISTINCT %I) FROM (%s) changes', TG_ARGV[0], changes) INTO domains;
    ELSE
        EXECUTE format('SELECT array_agg(DISTINCT relationship_set_id), array_agg(DISTINCT %I) FROM (%s) changes',
                       TG_ARGV[0], changes) INTO sets, sources;
        IF sets IS NULL THEN RETURN NULL; END IF;
    END IF;

    -- Shared subscriptions can change concurrently. Acquire before looking up
    -- membership and hold through commit so the following reads see the previous writer.
    PERFORM pg_advisory_xact_lock('tag_relationship_sets'::REGCLASS::OID::BIGINT);
    IF sets IS NOT NULL THEN
        SELECT array_agg(DISTINCT tag_domain_id)
        INTO domains
        FROM tag_domain_relationship_sets
        WHERE relationship_set_id = ANY (sets);
    END IF;

    FOR domain IN SELECT tag_domain_id FROM tag_domains WHERE tag_domain_id = ANY (domains) ORDER BY tag_domain_id
        LOOP
            IF TG_TABLE_NAME = 'tag_relationship_parents' THEN
                PERFORM refresh_tag_edges(domain, FALSE, sources);
            ELSIF TG_TABLE_NAME = 'tag_relationship_siblings' THEN
                PERFORM refresh_tag_edges(domain, TRUE, sources);
            ELSE
                PERFORM refresh_tag_aliases(domain, sources);
                PERFORM refresh_tag_edges(domain);
            END IF;
        END LOOP;
    RETURN NULL;
END;
$$;
