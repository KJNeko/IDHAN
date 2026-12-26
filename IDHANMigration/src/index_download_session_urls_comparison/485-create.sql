CREATE INDEX download_session_urls_comparison
    ON download_session_urls (download_session_id, md5(COALESCE(comparison_key, url)))
    WHERE state <> 'skipped_already_seen';
