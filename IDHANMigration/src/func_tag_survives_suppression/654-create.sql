-- Keep the recursive resolver out of the plan for ordinary tags. Otherwise
-- PostgreSQL can JIT compile the unused branch for each source of candidates.
CREATE FUNCTION tag_survives_suppression(record INTEGER, domain SMALLINT, tag INTEGER)
    RETURNS BOOLEAN
    LANGUAGE sql
    STABLE STRICT COST 20 SET jit = off AS
$$
SELECT EXISTS (SELECT
               FROM resolved_sibling_mappings r
               WHERE r.record_id = $1
                 AND r.tag_domain_id = $2
                 AND r.tag_id = $3);
$$;
