-- Follow direct hops, including uncommitted edits. For an unresolved alias
-- discard any incoming prefix and close the loop at the first repeated tag.
CREATE FUNCTION tag_cycle_alias_chain(domain SMALLINT, first_id INTEGER) RETURNS TEXT
    LANGUAGE plpgsql
    STABLE AS
$$
DECLARE
    ids        INTEGER[] := ARRAY [first_id];
    current_id INTEGER   := first_id;
    repeated   INTEGER;
BEGIN
    LOOP
        SELECT direct_id
        INTO current_id
        FROM active_tag_aliases
        WHERE tag_domain_id = domain
          AND source_id = current_id;
        EXIT WHEN NOT FOUND;
        repeated := array_position(ids, current_id);
        ids := array_append(ids, current_id);
        IF repeated IS NOT NULL THEN
            ids := ids[repeated:];
            EXIT;
        END IF;
    END LOOP;
    RETURN (SELECT string_agg(tag_cycle_label(id), ' -[alias]-> ' ORDER BY ord)
            FROM unnest(ids) WITH ORDINALITY AS chain(id, ord));
END;
$$;
