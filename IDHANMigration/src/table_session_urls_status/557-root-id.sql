ALTER TABLE session_urls_status
    ADD COLUMN root_id INTEGER;

-- The followed URL index excludes work without URLs. Traverse all children, including those
-- created by retries after a newer root was submitted to the same session.
CREATE INDEX IF NOT EXISTS session_urls_status_parent_idx ON session_urls_status (parent_id) WHERE parent_id IS NOT NULL;

WITH RECURSIVE ancestry (session_id, session_url_id, root_id) AS (SELECT session_id, session_url_id, session_url_id
                                                                  FROM session_urls_status
                                                                  WHERE parent_id IS NULL
                                                                  UNION ALL
                                                                  SELECT child.session_id, child.session_url_id, parent.root_id
                                                                  FROM ancestry AS parent
                                                                           JOIN session_urls_status AS child
                                                                                ON child.parent_id =
                                                                                   parent.session_url_id AND
                                                                                   child.session_id = parent.session_id)
UPDATE session_urls_status AS work
SET root_id = ancestry.root_id
FROM ancestry
WHERE work.session_url_id = ancestry.session_url_id;

-- Cycles and cross-session links have no reachable root. Fail the migration rather than
-- guessing which execution owns those rows.
ALTER TABLE session_urls_status
    ALTER COLUMN root_id SET NOT NULL,
    ADD CONSTRAINT session_urls_status_root_check CHECK ((parent_id IS NULL) = (root_id = session_url_id));

CREATE INDEX session_urls_status_root_id_idx ON session_urls_status (root_id, session_url_id);

CREATE TRIGGER trg_session_url_root
    BEFORE INSERT OR UPDATE OF session_url_id, session_id, parent_id, root_id
    ON session_urls_status
    FOR EACH ROW
EXECUTE FUNCTION session_url_root();
