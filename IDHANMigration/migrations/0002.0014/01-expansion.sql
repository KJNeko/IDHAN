LOCK TABLE tag_domains, tag_domain_aliases, tag_domain_parents, tag_domain_siblings,
    tag_mappings, file_info IN SHARE ROW EXCLUSIVE MODE;

-- Keep direct support even if a second, indirect path reaches the same tag.
-- A suppressed intermediate may invalidate only the indirect path.
CREATE TABLE expanded_domain_rules
(
    tag_domain_id smallint NOT NULL,
    kind          text     NOT NULL CHECK (kind IN ('parent', 'suppression')),
    src           integer  NOT NULL,
    dst           integer  NOT NULL,
    is_direct     boolean  NOT NULL,
    PRIMARY KEY (tag_domain_id, kind, src, dst),
    CHECK (src <> dst)
);
CREATE INDEX ON expanded_domain_rules (tag_domain_id, kind, dst, src);

-- A change can mute or restore other edges. Compare the normalized direct
-- pairs after cycle handling, then expand only changed sources and their
-- former predecessors. Every newly affected path crosses a changed source.
CREATE FUNCTION expand_domain_rules(d smallint)
    RETURNS TABLE
            (
                kind text,
                src  integer,
                dst  integer
            )
    LANGUAGE sql
    VOLATILE SET jit = off
AS
$$
WITH RECURSIVE
    edges AS MATERIALIZED (SELECT kind, src, dst
                           FROM normalized_domain_rules
                           WHERE tag_domain_id = d),
    changed AS MATERIALIZED (SELECT DISTINCT coalesce(e.kind, p.kind) kind, coalesce(e.src, p.src) src
                             FROM edges e
                                      FULL JOIN (SELECT kind, src, dst
                                                 FROM expanded_domain_rules
                                                 WHERE tag_domain_id = d AND is_direct) p USING (kind, src, dst)
                             WHERE e.src IS NULL
                                OR p.src IS NULL),
    roots AS MATERIALIZED (TABLE changed
                           UNION
                           SELECT p.kind, p.src
                           FROM changed c
                                    JOIN expanded_domain_rules p
                                         ON p.tag_domain_id = d AND p.kind = c.kind AND p.dst = c.src),
    paths(kind, src, dst) AS (SELECT e.kind, e.src, e.dst
                              FROM edges e
                                       JOIN roots USING (kind, src)
                              UNION
                              SELECT p.kind, p.src, e.dst
                              FROM paths p
                                       JOIN edges e ON e.kind = p.kind AND e.src = p.dst),
    obsolete AS (
        DELETE FROM expanded_domain_rules old USING roots r
            WHERE old.tag_domain_id = d AND old.kind = r.kind AND old.src = r.src
                AND NOT EXISTS (SELECT FROM paths p WHERE p.kind = old.kind AND p.src = old.src AND p.dst = old.dst)
            RETURNING old.kind,old.src,old.dst),
    published AS (
        INSERT INTO expanded_domain_rules (tag_domain_id, kind, src, dst, is_direct)
            SELECT d, p.kind, p.src, p.dst, e.dst IS NOT NULL
            FROM paths p
                     LEFT JOIN edges e USING (kind, src, dst)
            ON CONFLICT (tag_domain_id,kind,src,dst) DO UPDATE SET is_direct = excluded.is_direct
                WHERE expanded_domain_rules.is_direct <> excluded.is_direct
            RETURNING kind,src,dst)
    TABLE obsolete
UNION ALL
TABLE published
$$;

DO
$$
    DECLARE
        d smallint;
    BEGIN
        FOR d IN SELECT tag_domain_id FROM tag_domains
            LOOP
                PERFORM expand_domain_rules(d);
            END LOOP;
    END;
$$;
ANALYZE expanded_domain_rules;
