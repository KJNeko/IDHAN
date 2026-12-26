CREATE TABLE session_urls_status
(
    created_at     TIMESTAMPTZ        NOT NULL DEFAULT now(),
    finished_at    TIMESTAMPTZ,
    session_id     INTEGER            NOT NULL REFERENCES download_sessions (session_id) ON DELETE CASCADE,
    session_url_id SERIAL PRIMARY KEY,
    parent_id      INTEGER REFERENCES session_urls_status (session_url_id) ON DELETE CASCADE,
    status         session_url_status NOT NULL DEFAULT 'pending',
    url            TEXT               NOT NULL,
    tags           JSONB,
    error_message  TEXT
);
