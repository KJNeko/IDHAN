CREATE INDEX session_urls_status_root_idx ON session_urls_status (session_id, session_url_id)
    WHERE parent_id IS NULL;
