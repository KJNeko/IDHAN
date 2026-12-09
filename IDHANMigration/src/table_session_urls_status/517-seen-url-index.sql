CREATE INDEX session_urls_status_seen_url_idx ON session_urls_status (session_id, md5(url))
    WHERE url IS NOT NULL;
