CREATE INDEX session_urls_status_followed_url_idx ON session_urls_status (parent_id, md5(url))
    WHERE parent_id IS NOT NULL AND url IS NOT NULL;
