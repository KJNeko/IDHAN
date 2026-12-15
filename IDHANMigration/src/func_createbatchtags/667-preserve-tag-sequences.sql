CREATE OR REPLACE FUNCTION createbatchtags(
    namespaces TEXT[],
    subtags TEXT[]
)
    RETURNS TABLE
            (
                tag_id         INTEGER,
                namespace_text TEXT,
                subtag_text    TEXT
            )
AS
$$
    # variable_conflict use_column
BEGIN
    IF ARRAY_LENGTH(namespaces, 1) != ARRAY_LENGTH(subtags, 1) THEN
        RAISE EXCEPTION 'Arrays must have the same length. Namespaces: %, Subtags: %',
            ARRAY_LENGTH(namespaces, 1), ARRAY_LENGTH(subtags, 1);
    END IF;

    -- The stored tags.tag_text expression looks up the namespace by ID.
    -- It cannot see namespace inserts from a sibling CTE in the same statement.
    INSERT INTO tag_namespaces (namespace_text)
    SELECT DISTINCT fold_tag_text(n.name)
    FROM unnest(namespaces) AS n(name)
    WHERE NOT EXISTS (SELECT 1 FROM tag_namespaces ns WHERE ns.namespace_text = fold_tag_text(n.name))
    ORDER BY 1
    ON CONFLICT (namespace_text) DO NOTHING;

    -- Avoid advancing the tag sequence for existing keys, including repeated imports.
    RETURN QUERY
        WITH folded AS (SELECT t.ord, ns.namespace_id, ns.namespace_text, fold_tag_text(t.subtag_text) AS subtag_text
                        FROM unnest(namespaces, subtags) WITH ORDINALITY AS t(namespace_text, subtag_text, ord)
                                 JOIN tag_namespaces ns ON ns.namespace_text = fold_tag_text(t.namespace_text)),
             requested AS (SELECT DISTINCT namespace_id, subtag_text
                           FROM folded),
             existing AS (SELECT tag_id, namespace_id, subtag_text
                          FROM tags
                                   JOIN requested USING (namespace_id, subtag_text)),
             saved AS (
                 INSERT INTO tags (namespace_id, subtag_text)
                     SELECT r.namespace_id, r.subtag_text
                     FROM requested r
                     WHERE NOT EXISTS (SELECT 1
                                       FROM existing e
                                       WHERE e.namespace_id = r.namespace_id AND e.subtag_text = r.subtag_text)
                     ORDER BY r.namespace_id, r.subtag_text
                     ON CONFLICT (namespace_id, subtag_text) DO SELECT
                     RETURNING tags.tag_id, tags.namespace_id, tags.subtag_text),
             resolved AS (SELECT tag_id, namespace_id, subtag_text
                          FROM existing
                          UNION ALL
                          SELECT tag_id, namespace_id, subtag_text
                          FROM saved)
        SELECT resolved.tag_id, folded.namespace_text, folded.subtag_text
        FROM folded
                 JOIN resolved USING (namespace_id, subtag_text)
        ORDER BY folded.ord;
END;
$$ LANGUAGE plpgsql;
