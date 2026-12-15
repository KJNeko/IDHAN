CREATE FUNCTION validate_tag_relationships() RETURNS TRIGGER AS
$$
BEGIN
    -- Shared sets can affect multiple domains. Serialize graph validation until commit.
    PERFORM pg_advisory_xact_lock('tag_relationship_sets'::REGCLASS::OID::BIGINT);
    -- Identical edges from multiple sets collapse in tag_aliases. Different
    -- direct targets conflict even if both chains reach the same final tag.
    IF EXISTS (SELECT FROM tag_aliases GROUP BY tag_domain_id, aliased_id HAVING COUNT(*) > 1) THEN
        RAISE EXCEPTION 'Conflicting alias targets in tag domain';
    END IF;

    IF EXISTS (SELECT FROM tag_alias_paths WHERE source_id = target_id) THEN
        RAISE EXCEPTION 'Cycle detected in tag aliases';
    END IF;
    -- A visible child supports its parent. A visible older tag suppresses its
    -- younger sibling. A cycle in these dependencies can make visibility oscillate.
    IF EXISTS (WITH RECURSIVE
                   dependencies(domain_id, source, target) AS (SELECT tag_domain_id, child_id, parent_id
                                                               FROM tag_canonical_parents
                                                               UNION
                                                               SELECT tag_domain_id, older_id, younger_id
                                                               FROM tag_sibling_paths),
                   paths AS (SELECT *
                             FROM dependencies
                             UNION
                             SELECT p.domain_id, p.source, d.target
                             FROM paths p
                                      JOIN dependencies d ON d.domain_id = p.domain_id AND d.source = p.target)
               SELECT
               FROM paths
               WHERE source = target) THEN
        RAISE EXCEPTION 'Cycle detected in effective parent or sibling relationships';
    END IF;
    RETURN NULL;
END;
$$ LANGUAGE plpgsql SET jit = off;
