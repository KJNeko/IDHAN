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
    ORDER BY 1
    ON CONFLICT (namespace_text) DO NOTHING;

    RETURN QUERY
        WITH folded AS (SELECT t.ord,
                               fold_tag_text(t.namespace_text) AS namespace_text,
                               fold_tag_text(t.subtag_text)    AS subtag_text
                        FROM UNNEST(namespaces, subtags) WITH ORDINALITY AS t(namespace_text, subtag_text, ord)),
             tag_rows AS (
                 INSERT INTO tags (namespace_id, subtag_text)
                     SELECT DISTINCT tag_namespaces.namespace_id, folded.subtag_text
                     FROM folded
                              JOIN tag_namespaces ON tag_namespaces.namespace_text = folded.namespace_text
                     ORDER BY tag_namespaces.namespace_id, folded.subtag_text
                     ON CONFLICT (namespace_id, subtag_text) DO SELECT
                     RETURNING tags.tag_id, tags.namespace_id, tags.subtag_text)
        SELECT tag_rows.tag_id, folded.namespace_text, folded.subtag_text
        FROM folded
                 JOIN tag_namespaces ON tag_namespaces.namespace_text = folded.namespace_text
                 JOIN tag_rows ON tag_rows.namespace_id = tag_namespaces.namespace_id
            AND tag_rows.subtag_text = folded.subtag_text
        ORDER BY folded.ord;
END;
$$ LANGUAGE plpgsql;
