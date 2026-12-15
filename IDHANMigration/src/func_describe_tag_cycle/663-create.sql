-- Run only after validation has found a root on a cycle. Breadth-first
-- search retains one predecessor per tag even in a graph with many diamonds.
CREATE FUNCTION describe_tag_cycle(domain SMALLINT, start_id INTEGER) RETURNS TEXT
    LANGUAGE plpgsql
    STABLE AS
$$
DECLARE
    frontier     INTEGER[] := ARRAY [start_id];
    predecessors JSONB     := '{}'::JSONB;
    additions    JSONB;
    dst          INTEGER   := start_id;
    src          INTEGER;
    raw_src      INTEGER;
    raw_dst      INTEGER;
    is_sibling   BOOLEAN;
    relationship TEXT;
    description  TEXT      := tag_cycle_label(start_id);
    definitions  TEXT[]    := '{}';
BEGIN
    WHILE NOT predecessors ? start_id::text
        LOOP
            SELECT array_agg(id), jsonb_object_agg(id, prior)
            INTO frontier, additions
            FROM (SELECT target_id AS id, min(source_id) AS prior
                  FROM active_tag_edges
                  WHERE tag_domain_id = domain
                    AND source_id = ANY (frontier)
                    AND NOT predecessors ? target_id::text
                  GROUP BY target_id) step;
            IF frontier IS NULL THEN RETURN description; END IF;
            predecessors := predecessors || additions;
        END LOOP;

    -- Walk back to the start. A single canonical edge can be supported by
    -- several definitions. Prefer an aliased one to explain a collapsed edge.
    LOOP
        src := (predecessors ->> dst::text)::integer;
        SELECT sibling
        INTO STRICT is_sibling
        FROM active_tag_edges
        WHERE tag_domain_id = domain
          AND source_id = src
          AND target_id = dst
        ORDER BY sibling
        LIMIT 1;
        relationship := CASE WHEN is_sibling THEN 'older-to-younger' ELSE 'child-to-parent' END;
        description := tag_cycle_label(src) || ' -[' || relationship || ']-> ' || description;

        SELECT r.a, r.b
        INTO raw_src, raw_dst
        FROM (SELECT child_id, parent_id
              FROM tag_parents
              WHERE tag_domain_id = domain
                AND NOT is_sibling
              UNION ALL
              SELECT older_id, younger_id
              FROM tag_siblings
              WHERE tag_domain_id = domain
                AND is_sibling) r(a, b)
                 LEFT JOIN active_tag_aliases x ON x.tag_domain_id = domain AND x.source_id = r.a
                 LEFT JOIN active_tag_aliases y ON y.tag_domain_id = domain AND y.source_id = r.b
        WHERE COALESCE(x.target_id, r.a) = src
          AND COALESCE(y.target_id, r.b) = dst
          AND (r.a <> src OR r.b <> dst)
        ORDER BY r.a, r.b
        LIMIT 1;
        IF FOUND THEN
            definitions := array_prepend(format('stored %s (#%s -> #%s) resolves as [%s] -> [%s]',
                                                relationship, raw_src, raw_dst, tag_cycle_alias_chain(domain, raw_src),
                                                tag_cycle_alias_chain(domain, raw_dst)), definitions);
        END IF;
        EXIT WHEN src = start_id;
        dst := src;
    END LOOP;
    RETURN array_to_string(array_prepend(description, definitions), ' | ');
END;
$$;
