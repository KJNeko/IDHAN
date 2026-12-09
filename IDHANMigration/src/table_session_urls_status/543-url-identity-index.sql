CREATE INDEX session_urls_status_url_identity_idx
    ON session_urls_status (url_id, session_id) WHERE url_id IS NOT NULL;
