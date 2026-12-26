CREATE TABLE session_url_import
(
    session_url_id INTEGER PRIMARY KEY REFERENCES session_urls_status (session_url_id) ON DELETE CASCADE,
    payload        JSONB NOT NULL
);
