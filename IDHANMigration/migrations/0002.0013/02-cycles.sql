-- As in the effective graph, detect cycles across both kinds. Preserve the
-- original inputs for validation and for restoring edges when a cycle breaks.
CREATE TABLE muted_domain_edges
(
    tag_domain_id smallint,
    src           integer,
    dst           integer,
    PRIMARY KEY (tag_domain_id, src, dst)
);

WITH RECURSIVE reach(d, src, dst) AS (SELECT tag_domain_id, ideal_src, ideal_dst
                                      FROM domain_rule_support
                                      WHERE ideal_src <> ideal_dst
                                      UNION
                                      SELECT r.d, r.src, s.ideal_dst
                                      FROM reach r
                                               JOIN domain_rule_support s
                                                    ON s.tag_domain_id = r.d AND s.ideal_src = r.dst)
INSERT
INTO muted_domain_edges
SELECT DISTINCT s.tag_domain_id, s.ideal_src, s.ideal_dst
FROM domain_rule_support s
         JOIN reach r
              ON r.d = s.tag_domain_id AND r.src = s.ideal_dst AND r.dst = s.ideal_src
WHERE s.ideal_src <> s.ideal_dst;

CREATE FUNCTION sync_muted_domain_edges() RETURNS trigger
    LANGUAGE plpgsql
    SET jit = off AS
$$
BEGIN
    IF TG_OP <> 'INSERT' THEN
        -- Deletion can only shrink existing cycles. Check just the remaining
        -- muted pairs in affected domains when the last support disappears.
        DELETE
        FROM muted_domain_edges m USING removed r
        WHERE m.tag_domain_id = r.tag_domain_id
          AND m.src = r.ideal_src
          AND m.dst = r.ideal_dst
          AND NOT EXISTS (SELECT
                          FROM domain_rule_support s
                          WHERE s.tag_domain_id = m.tag_domain_id
                            AND s.ideal_src = m.src
                            AND s.ideal_dst = m.dst);
        IF FOUND THEN
            WITH RECURSIVE reach(d, src, dst) AS (SELECT tag_domain_id, src, dst
                                                  FROM muted_domain_edges
                                                  WHERE tag_domain_id IN (SELECT tag_domain_id FROM removed)
                                                  UNION
                                                  SELECT r.d, r.src, m.dst
                                                  FROM reach r
                                                           JOIN muted_domain_edges m
                                                                ON m.tag_domain_id = r.d AND m.src = r.dst)
            DELETE
            FROM muted_domain_edges m
            WHERE m.tag_domain_id IN (SELECT tag_domain_id FROM removed)
              AND NOT EXISTS (SELECT FROM reach r WHERE r.d = m.tag_domain_id AND r.src = m.dst AND r.dst = m.src);
        END IF;
    END IF;

    IF TG_OP <> 'DELETE' THEN
        -- Every new cycle includes an added pair. Follow paths starting
        -- there, then walk back only through vertices that can close the loop.
        WITH RECURSIVE
            forward(d, root, node) AS (SELECT tag_domain_id, ideal_src, ideal_dst
                                       FROM added
                                       WHERE ideal_src <> ideal_dst
                                       UNION
                                       SELECT f.d, f.root, s.ideal_dst
                                       FROM forward f
                                                JOIN domain_rule_support s
                                                     ON s.tag_domain_id = f.d AND s.ideal_src = f.node),
            returning_edges(d, root, src, dst) AS (SELECT d, root, root, root
                                                   FROM forward
                                                   WHERE root = node
                                                   UNION
                                                   SELECT r.d, r.root, s.ideal_src, s.ideal_dst
                                                   FROM returning_edges r
                                                            JOIN domain_rule_support s
                                                                 ON s.tag_domain_id = r.d AND s.ideal_dst = r.src
                                                            JOIN forward f ON f.d = r.d AND f.root = r.root AND f.node = s.ideal_src)
        INSERT
        INTO muted_domain_edges
        SELECT d, src, dst
        FROM returning_edges
        WHERE src <> dst
        ON CONFLICT DO NOTHING;
    END IF;
    RETURN NULL;
END;
$$;

CREATE TRIGGER mute_rule_insert
    AFTER INSERT
    ON domain_rule_support
    REFERENCING NEW TABLE AS added
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_muted_domain_edges();
CREATE TRIGGER mute_rule_delete
    AFTER DELETE
    ON domain_rule_support
    REFERENCING OLD TABLE AS removed
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_muted_domain_edges();
CREATE TRIGGER mute_rule_update
    AFTER UPDATE
    ON domain_rule_support
    REFERENCING OLD TABLE AS removed NEW TABLE AS added
    FOR EACH STATEMENT
EXECUTE FUNCTION sync_muted_domain_edges();

CREATE VIEW normalized_domain_rules AS
SELECT DISTINCT s.tag_domain_id, s.kind, s.ideal_src AS src, s.ideal_dst AS dst
FROM domain_rule_support s
WHERE s.ideal_src <> s.ideal_dst
  AND NOT EXISTS (SELECT
                  FROM muted_domain_edges m
                  WHERE m.tag_domain_id = s.tag_domain_id
                    AND m.src = s.ideal_src
                    AND m.dst = s.ideal_dst);

CREATE VIEW normalized_tag_parents AS
SELECT tag_domain_id, src AS child_tag_id, dst AS parent_tag_id
FROM normalized_domain_rules
WHERE kind = 'parent';

CREATE VIEW normalized_tag_suppressions AS
SELECT tag_domain_id, src AS older_id, dst AS younger_id
FROM normalized_domain_rules
WHERE kind = 'suppression';
