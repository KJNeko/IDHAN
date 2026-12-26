-- The first relationship stage sees only aliases owned by this domain.
-- Bind the input table at definition time so a refresh can use a restricted search path.
CREATE FUNCTION flatten_domain_aliases(d smallint)
    RETURNS TABLE
            (
                source_tag_id integer,
                ideal_id      integer
            )
    LANGUAGE sql
    STABLE SET jit = off SET work_mem = '64MB'
BEGIN
    ATOMIC
    WITH RECURSIVE
        edges AS NOT MATERIALIZED (SELECT a.source_tag_id src, a.target_tag_id dst
                                   FROM tag_domain_aliases a
                                   WHERE a.tag_domain_id = d),
        links AS MATERIALIZED (
            -- Only edges leading to another alias can be part of a cycle or a chain.
            SELECT e.src, e.dst, n.dst AS next_id
            FROM edges e
                     JOIN edges n ON n.src = e.dst),
        reach(src, dst) AS (SELECT src, dst
                            FROM links
                            UNION
                            SELECT r.src, l.dst
                            FROM reach r
                                     JOIN links l ON l.src = r.dst),
        cycles AS MATERIALIZED (SELECT src
                                FROM reach
                                WHERE src = dst),
        clean AS MATERIALIZED (SELECT * FROM links l WHERE NOT EXISTS (SELECT FROM cycles c WHERE c.src = l.src)),
        resolved(src, ideal) AS (
            -- Walk backwards from each terminal. Muting a cycle leaves its incoming
            -- edges intact, so the first cycle member reached is itself a terminal.
            SELECT l.src, CASE WHEN c.src IS NULL THEN l.next_id ELSE l.dst END
            FROM clean l
                     LEFT JOIN cycles c ON c.src = l.dst
            WHERE NOT EXISTS (SELECT FROM clean n WHERE n.src = l.dst)
            UNION ALL
            SELECT l.src, r.ideal
            FROM clean l
                     JOIN resolved r ON r.src = l.dst)
    SELECT e.src, coalesce(r.ideal, e.dst)
    FROM edges e
             LEFT JOIN resolved r ON r.src = e.src
    WHERE NOT EXISTS (SELECT FROM cycles c WHERE c.src = e.src);
END;

CREATE FUNCTION create_domain_alias_view(d smallint) RETURNS void
    LANGUAGE plpgsql AS
$$
DECLARE
    view_name text := 'flattened_tag_aliases_domain_' || d;
BEGIN
    EXECUTE format('CREATE MATERIALIZED VIEW %I AS SELECT * FROM flatten_domain_aliases(%L::smallint)',
                   view_name, d);
    EXECUTE format('CREATE UNIQUE INDEX ON %I (source_tag_id)', view_name);
END;
$$;

CREATE FUNCTION manage_domain_alias_view() RETURNS trigger
    LANGUAGE plpgsql AS
$$
BEGIN
    IF TG_OP = 'DELETE' THEN
        EXECUTE format('DROP MATERIALIZED VIEW %I', 'flattened_tag_aliases_domain_' || OLD.tag_domain_id);
    ELSE
        PERFORM create_domain_alias_view(NEW.tag_domain_id);
    END IF;
    RETURN NULL;
END;
$$;

LOCK TABLE tag_domains, tag_domain_aliases IN SHARE ROW EXCLUSIVE MODE;
ANALYZE tag_domain_aliases;
CREATE TRIGGER manage_domain_alias_view
    AFTER INSERT OR DELETE
    ON tag_domains
    FOR EACH ROW
EXECUTE FUNCTION manage_domain_alias_view();
SELECT create_domain_alias_view(tag_domain_id)
FROM tag_domains;

-- Source graph revisions already serialize domain edits. Keep alias invalidation
-- separate so changes to parents, siblings and shared sets never queue a refresh.
ALTER TABLE tag_graphs
    ADD COLUMN aliases_dirty boolean NOT NULL DEFAULT false;

CREATE FUNCTION mark_domain_aliases_dirty() RETURNS trigger
    LANGUAGE plpgsql AS
$$
DECLARE
    owners smallint[];
BEGIN
    IF TG_OP = 'INSERT' THEN
        owners := ARRAY(SELECT DISTINCT tag_domain_id FROM added);
    ELSIF TG_OP = 'DELETE' THEN
        owners := ARRAY(SELECT DISTINCT tag_domain_id FROM removed);
    ELSE
        owners := ARRAY(SELECT tag_domain_id FROM added UNION SELECT tag_domain_id FROM removed);
    END IF;
    UPDATE tag_graphs
    SET aliases_dirty = true
    WHERE stage = 'domain'
      AND tag_domain_id = ANY (owners)
      AND NOT aliases_dirty;
    RETURN NULL;
END;
$$;

CREATE TRIGGER mark_alias_insert
    AFTER INSERT
    ON tag_domain_aliases
    REFERENCING NEW TABLE AS added
    FOR EACH STATEMENT
EXECUTE FUNCTION mark_domain_aliases_dirty();
CREATE TRIGGER mark_alias_update
    AFTER UPDATE
    ON tag_domain_aliases
    REFERENCING OLD TABLE AS removed NEW TABLE AS added
    FOR EACH STATEMENT
EXECUTE FUNCTION mark_domain_aliases_dirty();
CREATE TRIGGER mark_alias_delete
    AFTER DELETE
    ON tag_domain_aliases
    REFERENCING OLD TABLE AS removed
    FOR EACH STATEMENT
EXECUTE FUNCTION mark_domain_aliases_dirty();

CREATE FUNCTION refresh_next_domain_alias_view() RETURNS boolean
    LANGUAGE plpgsql AS
$$
DECLARE
    g tag_graphs;
BEGIN
    SELECT *
    INTO g
    FROM tag_graphs
    WHERE stage = 'domain'
      AND aliases_dirty
    ORDER BY tag_domain_id
    LIMIT 1;
    IF NOT FOUND THEN
        RETURN false;
    END IF;
    -- Do not hold the source graph row lock during a potentially large refresh.
    -- If another edit arrived in the meantime, leave it queued for another pass.
    EXECUTE format('REFRESH MATERIALIZED VIEW %I', 'flattened_tag_aliases_domain_' || g.tag_domain_id);
    UPDATE tag_graphs SET aliases_dirty = false WHERE graph_id = g.graph_id AND revision = g.revision;
    RETURN true;
END;
$$;
