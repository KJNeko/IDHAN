CREATE FUNCTION sync_set_aliases() RETURNS trigger
    LANGUAGE plpgsql
    SET jit = off AS
$$
DECLARE
    edits text;
BEGIN
    edits := CASE TG_OP
                 WHEN 'INSERT' THEN 'SELECT tag_domain_id, source_tag_id FROM added'
                 WHEN 'DELETE' THEN 'SELECT tag_domain_id, source_tag_id FROM removed'
                 ELSE 'SELECT tag_domain_id, source_tag_id FROM added
              UNION SELECT tag_domain_id, source_tag_id FROM removed'
        END;

    -- Every removed edge starts at a seed, so walking backwards over the
    -- remaining edges also reaches every old dependent. UNION stops cycles.
    EXECUTE format($query$
        WITH RECURSIVE affected(d, src) AS (
            (%s)
            UNION
            SELECT a.d, p.source_tag_id
            FROM affected a CROSS JOIN LATERAL (
                -- Keep the reverse lookup indexed even for a tiny edit on PTR.
                SELECT source_tag_id FROM merged_set_aliases
                WHERE tag_domain_id = a.d AND target_tag_id = a.src OFFSET 0
            ) p
        ), walk(d, src, current_id, path, finished) AS (
            SELECT d, src, src, ARRAY[src], false FROM affected
            UNION ALL
            SELECT w.d, w.src, coalesce(p.target_tag_id, w.current_id),
                   w.path || p.target_tag_id,
                   p.target_tag_id IS NULL OR p.target_tag_id = ANY(w.path)
            FROM walk w LEFT JOIN LATERAL (
                SELECT target_tag_id FROM merged_set_aliases
                WHERE tag_domain_id = w.d AND source_tag_id = w.current_id LIMIT 1
            ) p ON true
            WHERE NOT w.finished
        ), resolved AS MATERIALIZED (
            -- The first repeated tag is the entry into a muted cycle.
            SELECT d, src, current_id AS ideal FROM walk WHERE finished
        ), obsolete AS (
            -- Deleted sources and cycle members resolve to themselves.
            DELETE FROM flattened_set_aliases f USING resolved r
            WHERE r.src = r.ideal AND f.tag_domain_id = r.d AND f.source_tag_id = r.src
        )
        INSERT INTO flattened_set_aliases (tag_domain_id, source_tag_id, ideal_id)
        SELECT d, src, ideal FROM resolved WHERE src <> ideal
        ON CONFLICT (tag_domain_id, source_tag_id) DO UPDATE SET ideal_id = excluded.ideal_id
        WHERE flattened_set_aliases.ideal_id <> excluded.ideal_id
    $query$, edits);
    RETURN NULL;
END;
$$;

CREATE TRIGGER sync_alias_insert
    AFTER INSERT
    ON merged_set_aliases
    REFERENCING NEW TABLE AS added
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_set_aliases();
CREATE TRIGGER sync_alias_update
    AFTER UPDATE
    ON merged_set_aliases
    REFERENCING OLD TABLE AS removed NEW TABLE AS added
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_set_aliases();
CREATE TRIGGER sync_alias_delete
    AFTER DELETE
    ON merged_set_aliases
    REFERENCING OLD TABLE AS removed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_set_aliases();

INSERT INTO merged_set_aliases TABLE set_alias_sources;
ANALYZE flattened_set_aliases;
