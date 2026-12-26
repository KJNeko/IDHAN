ALTER TABLE tag_relationship_sets
    ADD COLUMN score integer NOT NULL DEFAULT 0;

CREATE FUNCTION set_rule_reaches(p integer, start_id bigint, end_id bigint) RETURNS boolean
    LANGUAGE sql
    STABLE AS
$$
WITH RECURSIVE walk(id) AS (SELECT start_id
                            UNION
                            SELECT e.ideal_dst
                            FROM walk w
                                     JOIN program_rule_support e ON e.program_id = p AND e.ideal_src = w.id)
SELECT EXISTS(SELECT FROM walk WHERE id = end_id)
$$;

-- Reconsider rejected rules on every edit, including a change of score.
-- Resolve both kinds of dependencies together. An alias contracts two
-- vertices and is unsafe if either already reaches the other.
CREATE FUNCTION compile_scored_rules(p integer) RETURNS void
    LANGUAGE plpgsql
    SET jit = off AS
$$
DECLARE
    selection integer[];
    edge      record;
    x         bigint;
    y         bigint;
BEGIN
    SELECT set_ids INTO STRICT selection FROM tag_programs WHERE program_id = p AND domain_id IS NULL;
    DELETE FROM program_aliases WHERE program_id = p;
    DELETE FROM program_rule_support WHERE program_id = p;

    -- A rule shared by several sets inherits the highest selected set score.
    FOR edge IN SELECT kind, src, dst
                FROM tag_rule_sources r
                         JOIN tag_relationship_sets s ON s.relationship_set_id = r.set_id
                WHERE r.tag_domain_id IS NULL
                  AND r.set_id = ANY (selection)
                GROUP BY kind, src, dst
                ORDER BY max(s.score) DESC, kind COLLATE "C", src, dst
        LOOP
            SELECT coalesce((SELECT ideal FROM program_aliases WHERE program_id = p AND src = edge.src), edge.src),
                   coalesce((SELECT ideal FROM program_aliases WHERE program_id = p AND src = edge.dst), edge.dst)
            INTO x, y;
            IF x = y OR set_rule_reaches(p, y, x) THEN CONTINUE; END IF;

            IF edge.kind = 'alias' THEN
                IF x <> edge.src OR set_rule_reaches(p, x, y) THEN CONTINUE; END IF;
                INSERT INTO program_aliases VALUES (p, x, edge.dst, y);
                UPDATE program_aliases SET ideal = y WHERE program_id = p AND ideal = x;
                UPDATE program_rule_support SET ideal_src = y WHERE program_id = p AND ideal_src = x;
                UPDATE program_rule_support SET ideal_dst = y WHERE program_id = p AND ideal_dst = x;
            ELSE
                INSERT INTO program_rule_support VALUES (p, edge.kind, edge.src, edge.dst, x, y);
            END IF;
        END LOOP;
END;
$$;
