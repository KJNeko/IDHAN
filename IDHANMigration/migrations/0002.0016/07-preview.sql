-- The preview endpoint runs in a repeatable-read transaction and always
-- rolls back. Reuse the same compiler, even for hypothetical selections.
DROP FUNCTION preview_tag_rules(smallint, integer[], integer[], boolean);
CREATE FUNCTION preview_tag_rules(d smallint, inputs integer[], selected integer[], inspect boolean)
    RETURNS TABLE
            (
                kind         text,
                tag_id       integer,
                tag_text     text,
                related_id   integer,
                related_text text,
                set_id       integer,
                stage        text
            )
    LANGUAGE plpgsql
    SET jit = off
AS
$$
    # variable_conflict use_column
DECLARE
    local_id   integer;
    shared_id  integer;
    ephemeral  boolean;
    p          integer;
    direct     integer[];
    candidates integer[];
    visible    integer[];
BEGIN
    SELECT local_program INTO local_id FROM domain_programs WHERE tag_domain_id = d;
    IF NOT FOUND OR EXISTS(SELECT unnest(inputs) EXCEPT SELECT tag_id FROM tags WHERE tag_id = ANY (inputs))
        OR EXISTS(SELECT unnest(selected) EXCEPT SELECT relationship_set_id FROM tag_relationship_sets) THEN
        RAISE EXCEPTION 'Unknown preview input';
    END IF;
    IF inspect THEN
        RETURN QUERY
            SELECT r.kind,
                   r.src,
                   a.tag_text,
                   r.dst,
                   b.tag_text,
                   r.set_id,
                   CASE WHEN r.set_id = 0 THEN 'domain' ELSE 'sets' END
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

    selected := ARRAY(SELECT DISTINCT unnest(selected) ORDER BY 1);
    SELECT NOT EXISTS(SELECT FROM tag_programs WHERE set_ids = selected) INTO ephemeral;
    shared_id := ensure_set_program(selected);
    FOREACH p IN ARRAY ARRAY [local_id,shared_id]
        LOOP
            EXIT WHEN p IS NULL;
            direct := ARRAY(SELECT DISTINCT coalesce(a.ideal, t)
                            FROM unnest(inputs) x(t)
                                     LEFT JOIN program_aliases a ON a.program_id = p AND a.src = t);
            candidates := ARRAY(SELECT unnest(direct)
                                UNION
                                SELECT dst
                                FROM program_paths
                                WHERE program_id = p
                                  AND kind = 'parent'
                                  AND src = ANY (direct)
                                ORDER BY 1);
            visible := supported_program_tags(p, direct, candidates);

            RETURN QUERY
                WITH steps AS (SELECT 'alias' AS kind, src, ideal AS dst
                               FROM program_aliases
                               WHERE program_id = p
                                 AND src = ANY (inputs)
                               UNION ALL
                               SELECT kind, src, dst
                               FROM program_paths
                               WHERE program_id = p
                                 AND ((kind = 'parent' AND is_direct AND src = ANY (candidates))
                                   OR (kind = 'suppresses' AND src = ANY (visible) AND dst = ANY (candidates)))
                               UNION ALL
                               SELECT CASE WHEN t = ANY (visible) THEN 'visible' ELSE 'removed' END, t, t
                               FROM unnest(candidates) x(t))
                SELECT s.kind,
                       s.src,
                       a.tag_text,
                       s.dst,
                       b.tag_text,
                       0,
                       CASE WHEN p = local_id THEN 'domain' ELSE 'sets' END
                FROM steps s
                         JOIN tags a ON a.tag_id = s.src
                         JOIN tags b ON b.tag_id = s.dst
                ORDER BY s.kind, a.tag_text, b.tag_text;
            inputs := visible;
        END LOOP;
    -- A direct SQL caller may commit the transaction.
    IF ephemeral THEN DELETE FROM tag_programs WHERE program_id = shared_id; END IF;
END;
$$;

-- Preserve the original spelling and each surviving direct parent source.
-- A set can rename a domain parent, or hide its child independently.
CREATE FUNCTION tag_provenance(r integer)
    RETURNS TABLE
            (
                tag_id          integer,
                tag_domain_id   smallint,
                original_tag_id integer,
                origin_id       integer
            )
    LANGUAGE sql
    STABLE
AS
$$
WITH tags_here AS MATERIALIZED (SELECT m.*, p.local_program, p.set_program
                                FROM resolved_tag_mappings m
                                         JOIN domain_programs p USING (tag_domain_id)
                                WHERE m.record_id = r),
     passed AS (SELECT m.*, coalesce(a.ideal, m.tag_id) AS output
                FROM tags_here m
                         LEFT JOIN program_aliases a ON a.program_id = m.set_program AND a.src = m.tag_id
                WHERE m.domain_visible),
     sources AS (SELECT t.output, t.tag_domain_id, m.tag_id, NULL::integer
                 FROM passed t
                          JOIN active_tag_mappings m ON m.tag_domain_id = t.tag_domain_id AND m.record_id = r
                     AND coalesce(m.ideal_id, m.tag_id) = t.tag_id
                 UNION
                 SELECT t.output, t.tag_domain_id, NULL, c.tag_id
                 FROM passed t
                          JOIN program_paths e
                               ON e.program_id = t.local_program AND e.kind = 'parent' AND e.is_direct AND
                                  e.dst = t.tag_id
                          JOIN passed c ON c.tag_domain_id = t.tag_domain_id AND c.tag_id = e.src
                 UNION
                 SELECT e.dst, c.tag_domain_id, NULL, c.tag_id
                 FROM tags_here c
                          JOIN program_paths e ON e.program_id = c.set_program AND e.kind = 'parent' AND e.is_direct AND
                                                  e.src = c.tag_id
                 WHERE c.final_visible)
SELECT s.*
FROM sources s
         JOIN tags_here v ON v.tag_domain_id = s.tag_domain_id AND v.tag_id = s.output
WHERE v.final_visible
$$;
