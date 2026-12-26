CREATE UNIQUE INDEX session_urls_status_url_import_idx
    ON session_urls_status (parent_id, md5(url), md5(url_import::text))
    WHERE url_import IS NOT NULL;
