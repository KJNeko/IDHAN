-- PostgreSQL 18 needs a separate statement to see rows inserted by concurrent writers.
CREATE OR REPLACE FUNCTION createbatchtags(namespaces text[], subtags text[])
    RETURNS TABLE
            (
                tag_id         integer,
                namespace_text text,
                subtag_text    text
            )
    LANGUAGE plpgsql
AS
$$
    # variable_conflict use_column
BEGIN
    IF array_length(namespaces, 1) != array_length(subtags, 1) THEN
        RAISE EXCEPTION 'Arrays must have the same length. Namespaces: %, Subtags: %',
            array_length(namespaces, 1), array_length(subtags, 1);
    END IF;

    INSERT INTO tag_namespaces (namespace_text)
    SELECT DISTINCT fold_tag_text(n.name)
    FROM unnest(namespaces) AS n(name)
    WHERE NOT EXISTS (SELECT 1 FROM tag_namespaces ns WHERE ns.namespace_text = fold_tag_text(n.name))
    ORDER BY 1
    ON CONFLICT (namespace_text) DO NOTHING;

    -- Skip known keys before allocating serial IDs and acquire new keys in a consistent order.
    INSERT INTO tags (namespace_id, subtag_text)
    SELECT DISTINCT ns.namespace_id, fold_tag_text(t.subtag_text)
    FROM unnest(namespaces, subtags) AS t(namespace_text, subtag_text)
             JOIN tag_namespaces ns ON ns.namespace_text = fold_tag_text(t.namespace_text)
    WHERE NOT EXISTS (SELECT 1
                      FROM tags existing
                      WHERE existing.namespace_id = ns.namespace_id
                        AND existing.subtag_text = fold_tag_text(t.subtag_text))
    ORDER BY 1, 2
    ON CONFLICT (namespace_id, subtag_text) DO NOTHING;

    RETURN QUERY
        SELECT tags.tag_id, ns.namespace_text, tags.subtag_text
        FROM unnest(namespaces, subtags) WITH ORDINALITY AS t(namespace_text, subtag_text, ord)
                 JOIN tag_namespaces ns ON ns.namespace_text = fold_tag_text(t.namespace_text)
                 JOIN tags ON tags.namespace_id = ns.namespace_id AND tags.subtag_text = fold_tag_text(t.subtag_text)
        ORDER BY t.ord;
END;
$$;
