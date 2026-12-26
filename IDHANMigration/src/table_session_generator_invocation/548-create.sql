CREATE TABLE session_generator_invocation
(
    session_url_id INTEGER PRIMARY KEY REFERENCES session_urls_status (session_url_id) ON DELETE CASCADE,
    payload        JSONB NOT NULL
);
