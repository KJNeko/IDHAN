-- Both the inspector and the test bench read the direct rules with provenance.
CREATE VIEW tag_rule_sources AS
SELECT tag_domain_id, 0 AS set_id, 'alias'::text AS kind, source_tag_id AS src, target_tag_id AS dst
FROM tag_domain_aliases
UNION ALL
SELECT tag_domain_id, 0, 'parent', child_tag_id, parent_tag_id
FROM tag_domain_parents
UNION ALL
SELECT tag_domain_id, 0, 'suppresses', older_id, younger_id
FROM tag_domain_siblings
UNION ALL
SELECT NULL, relationship_set_id, 'alias', source_tag_id, target_tag_id
FROM tag_relationship_aliases
UNION ALL
SELECT NULL, relationship_set_id, 'parent', child_tag_id, parent_tag_id
FROM tag_relationship_parents
UNION ALL
SELECT NULL, relationship_set_id, 'suppresses', older_id, younger_id
FROM tag_relationship_siblings;

-- One call per preview transaction. The API always rolls the transaction back.
CREATE FUNCTION preview_tag_rules(d smallint, inputs integer[], selected integer[], inspect boolean)
    RETURNS TABLE
            (
                kind         text,
                tag_id       integer,
                tag_text     text,
                related_id   integer,
                related_text text,
                set_id       integer
            )
    LANGUAGE plpgsql
    SET search_path = idhan,public,ag_catalog SET jit = off
AS
$$
    # variable_conflict use_column
DECLARE
    tolerate      boolean;
    direct        integer[];
    candidates    integer[];
    visible       integer[];
    use_published boolean;
BEGIN
    SELECT mute_tag_cycles INTO tolerate FROM tag_domains WHERE tag_domain_id = d;
    IF NOT FOUND OR EXISTS (SELECT unnest(inputs) EXCEPT SELECT tag_id FROM tags WHERE tag_id = ANY (inputs))
        OR EXISTS (SELECT unnest(selected) EXCEPT SELECT relationship_set_id FROM tag_relationship_sets) THEN
        RAISE EXCEPTION 'Unknown preview input';
    END IF;

    IF inspect THEN
        RETURN QUERY
            SELECT r.kind, r.src, a.tag_text, r.dst, b.tag_text, r.set_id
            FROM (SELECT *
                  FROM tag_rule_sources
                  WHERE (tag_domain_id = d OR set_id = ANY (selected))
                    AND (src = inputs[1] OR dst = inputs[1])
                  ORDER BY kind, set_id, src, dst
                  LIMIT 501) r
                     JOIN tags a ON a.tag_id = r.src
                     JOIN tags b ON b.tag_id = r.dst
            ORDER BY r.kind, r.set_id, r.src, r.dst;
        RETURN;
    END IF;

    SELECT built_revision = revision AND ARRAY(
                                                 SELECT relationship_set_id
                                                 FROM tag_relationship_set_domains
                                                 WHERE tag_domain_id = d
                                                 ORDER BY 1
                                         ) = ARRAY(SELECT DISTINCT unnest(selected) ORDER BY 1)
    INTO use_published
    FROM tag_graphs
    WHERE stage = 'effective'
      AND tag_domain_id = d;

    IF use_published IS NOT TRUE THEN
        -- Compile only into transaction-local tables. Changing the search path
        -- also forces cached compiler plans to resolve these relations afresh.
        CREATE TEMP TABLE tag_relationship_set_domains ON COMMIT DROP AS
        SELECT d AS tag_domain_id, unnest(selected) AS relationship_set_id;
        CREATE TEMP TABLE effective_tag_aliases
        (
            LIKE idhan.effective_tag_aliases INCLUDING INDEXES
        ) ON COMMIT DROP;
        CREATE TEMP TABLE effective_tag_parents
        (
            LIKE idhan.effective_tag_parents INCLUDING INDEXES
        ) ON COMMIT DROP;
        CREATE TEMP TABLE effective_tag_siblings
        (
            LIKE idhan.effective_tag_siblings INCLUDING INDEXES
        ) ON COMMIT DROP;
        CREATE TEMP TABLE tag_parents ON COMMIT DROP AS
        SELECT d AS tag_domain_id, src AS child_id, dst AS parent_id
        FROM idhan.tag_rule_sources
        WHERE kind = 'parent'
          AND (tag_domain_id = d OR set_id = ANY (selected));
        CREATE TEMP TABLE tag_siblings ON COMMIT DROP AS
        SELECT d AS tag_domain_id, src AS older_id, dst AS younger_id
        FROM idhan.tag_rule_sources
        WHERE kind = 'suppresses'
          AND (tag_domain_id = d OR set_id = ANY (selected));
        SET LOCAL search_path = pg_temp,idhan,public,ag_catalog;
        PERFORM compile_tag_aliases(d, tolerate);
        PERFORM compile_tag_rules(d, tolerate);
    END IF;

    direct := ARRAY(SELECT DISTINCT coalesce(a.target_tag_id, t)
                    FROM unnest(inputs) t
                             LEFT JOIN effective_tag_aliases a ON a.tag_domain_id = d AND a.source_tag_id = t);
    candidates := ARRAY(SELECT unnest(direct)
                        UNION
                        SELECT parent_tag_id
                        FROM effective_tag_parents
                        WHERE tag_domain_id = d
                          AND child_tag_id = ANY (direct)
                        ORDER BY 1);
    visible := supported_tags(d, direct, candidates);

    RETURN QUERY
        WITH steps AS (SELECT 'alias' AS kind, source_tag_id src, target_tag_id dst
                       FROM effective_tag_aliases
                       WHERE tag_domain_id = d
                         AND source_tag_id = ANY (inputs)
                       UNION ALL
                       SELECT 'parent', child_tag_id, parent_tag_id
                       FROM effective_tag_parents
                       WHERE tag_domain_id = d
                         AND is_direct
                         AND child_tag_id = ANY (candidates)
                       UNION ALL
                       SELECT 'suppresses', older_id, younger_id
                       FROM effective_tag_siblings
                       WHERE tag_domain_id = d
                         AND older_id = ANY (visible)
                         AND younger_id = ANY (candidates)
                       UNION ALL
                       SELECT CASE WHEN t = ANY (visible) THEN 'visible' ELSE 'removed' END, t, t
                       FROM unnest(candidates) t)
        SELECT s.kind, s.src, a.tag_text, s.dst, b.tag_text, 0
        FROM steps s
                 JOIN tags a ON a.tag_id = s.src
                 JOIN tags b ON b.tag_id = s.dst
        ORDER BY s.kind, a.tag_text, b.tag_text;
END;
$$;
