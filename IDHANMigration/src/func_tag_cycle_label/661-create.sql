-- Quote tag text so a newline or quote in a tag cannot forge another log line.
CREATE FUNCTION tag_cycle_label(id INTEGER) RETURNS TEXT
    LANGUAGE sql
    STABLE AS
$$
SELECT format('#%s %s', $1, to_json(tag_text))
FROM tags
WHERE tag_id = $1;
$$;
