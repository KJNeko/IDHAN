-- Rebuild from the authoritative rules. A queued snapshot may be stale.
LOCK TABLE tag_domains, tag_domain_aliases IN SHARE ROW EXCLUSIVE MODE;
DROP TRIGGER mark_alias_insert ON tag_domain_aliases;
DROP TRIGGER mark_alias_update ON tag_domain_aliases;
DROP TRIGGER mark_alias_delete ON tag_domain_aliases;
DROP FUNCTION mark_domain_aliases_dirty();
DROP FUNCTION refresh_next_domain_alias_view();
ALTER TABLE tag_graphs
    DROP COLUMN aliases_dirty;
DROP TRIGGER manage_domain_alias_view ON tag_domains;
DROP FUNCTION manage_domain_alias_view();
DROP FUNCTION create_domain_alias_view(smallint);

CREATE TABLE flattened_tag_aliases
(
    tag_domain_id smallint NOT NULL,
    source_tag_id integer  NOT NULL,
    ideal_id      integer  NOT NULL,
    CHECK (source_tag_id <> ideal_id)
) PARTITION BY LIST (tag_domain_id);

CREATE FUNCTION create_domain_alias_partition(d smallint) RETURNS void
    LANGUAGE plpgsql AS
$$
BEGIN
    EXECUTE format('CREATE TABLE %I PARTITION OF flattened_tag_aliases FOR VALUES IN (%s)',
                   'flattened_tag_aliases_domain_' || d, d);
END;
$$;

DO
$$
    DECLARE
        d smallint;
    BEGIN
        FOR d IN SELECT tag_domain_id FROM tag_domains
            LOOP
                EXECUTE format('DROP MATERIALIZED VIEW %I', 'flattened_tag_aliases_domain_' || d);
                PERFORM create_domain_alias_partition(d);
                INSERT INTO flattened_tag_aliases (tag_domain_id, source_tag_id, ideal_id)
                SELECT d, source_tag_id, ideal_id
                FROM flatten_domain_aliases(d);
            END LOOP;
    END;
$$;

ALTER TABLE flattened_tag_aliases
    ADD PRIMARY KEY (tag_domain_id, source_tag_id);
CREATE INDEX flattened_tag_aliases_by_ideal ON flattened_tag_aliases (tag_domain_id, ideal_id);
ANALYZE flattened_tag_aliases;

CREATE FUNCTION manage_domain_alias_partition() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    IF TG_OP = 'DELETE' THEN
        EXECUTE format('DROP TABLE %I', 'flattened_tag_aliases_domain_' || OLD.tag_domain_id);
    ELSE
        PERFORM create_domain_alias_partition(NEW.tag_domain_id);
    END IF;
    RETURN NULL;
END;
$$;

CREATE TRIGGER manage_domain_alias_partition
    AFTER INSERT OR DELETE
    ON tag_domains
    FOR EACH ROW
EXECUTE FUNCTION manage_domain_alias_partition();

-- graph_* runs first and locks the domain graph until commit. This next
-- statement sees earlier writers after waiting for that lock at READ COMMITTED.
CREATE FUNCTION sync_domain_aliases() RETURNS trigger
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
                SELECT source_tag_id FROM tag_domain_aliases
                WHERE tag_domain_id = a.d AND target_tag_id = a.src OFFSET 0
            ) p
        ), walk(d, src, current_id, path, finished) AS (
            SELECT d, src, src, ARRAY[src], false FROM affected
            UNION ALL
            SELECT w.d, w.src, coalesce(p.target_tag_id, w.current_id),
                   w.path || p.target_tag_id,
                   p.target_tag_id IS NULL OR p.target_tag_id = ANY(w.path)
            FROM walk w LEFT JOIN LATERAL (
                SELECT target_tag_id FROM tag_domain_aliases
                WHERE tag_domain_id = w.d AND source_tag_id = w.current_id LIMIT 1
            ) p ON true
            WHERE NOT w.finished
        ), resolved AS MATERIALIZED (
            -- The first repeated tag is the entry into a muted cycle.
            SELECT d, src, current_id AS ideal FROM walk WHERE finished
        ), obsolete AS (
            -- Deleted sources and cycle members resolve to themselves.
            DELETE FROM flattened_tag_aliases f USING resolved r
            WHERE r.src = r.ideal AND f.tag_domain_id = r.d AND f.source_tag_id = r.src
        )
        INSERT INTO flattened_tag_aliases (tag_domain_id, source_tag_id, ideal_id)
        SELECT d, src, ideal FROM resolved WHERE src <> ideal
        ON CONFLICT (tag_domain_id, source_tag_id) DO UPDATE SET ideal_id = excluded.ideal_id
        WHERE flattened_tag_aliases.ideal_id <> excluded.ideal_id
    $query$, edits);
    RETURN NULL;
END;
$$;

CREATE TRIGGER sync_alias_insert
    AFTER INSERT
    ON tag_domain_aliases
    REFERENCING NEW TABLE AS added
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_domain_aliases();
CREATE TRIGGER sync_alias_update
    AFTER UPDATE
    ON tag_domain_aliases
    REFERENCING OLD TABLE AS removed NEW TABLE AS added
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_domain_aliases();
CREATE TRIGGER sync_alias_delete
    AFTER DELETE
    ON tag_domain_aliases
    REFERENCING OLD TABLE AS removed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_domain_aliases();
