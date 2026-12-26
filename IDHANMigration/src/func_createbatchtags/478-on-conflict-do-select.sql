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

    RETURN QUERY
        WITH folded AS (SELECT t.ord,
                               CASEFOLD(NORMALIZE(t.namespace_text, NFC))              AS namespace_text,
                               NORMALIZE(CASEFOLD(NORMALIZE(t.subtag_text, NFC)), NFC) AS subtag_text
                        FROM UNNEST(namespaces, subtags) WITH ORDINALITY AS t(namespace_text, subtag_text, ord)),
             namespace_rows AS (
                 INSERT INTO tag_namespaces (namespace_text)
                     SELECT DISTINCT folded.namespace_text
                     FROM folded
                     ORDER BY folded.namespace_text
                     ON CONFLICT (namespace_text) DO SELECT
                     RETURNING tag_namespaces.namespace_id, tag_namespaces.namespace_text),
             tag_rows AS (
                 INSERT INTO tags (namespace_id, subtag_text)
                     SELECT DISTINCT namespace_rows.namespace_id, folded.subtag_text
                     FROM folded
                              JOIN namespace_rows ON namespace_rows.namespace_text = folded.namespace_text
                     ORDER BY namespace_rows.namespace_id, folded.subtag_text
                     ON CONFLICT (namespace_id, subtag_text) DO SELECT
                     RETURNING tags.tag_id, tags.namespace_id, tags.subtag_text)
        SELECT tag_rows.tag_id, folded.namespace_text, folded.subtag_text
        FROM folded
                 JOIN namespace_rows ON namespace_rows.namespace_text = folded.namespace_text
                 JOIN tag_rows ON tag_rows.namespace_id = namespace_rows.namespace_id
            AND tag_rows.subtag_text = folded.subtag_text
        ORDER BY folded.ord;
END;
$$ LANGUAGE plpgsql;
