CREATE TABLE session_url_records
(
    session_url_id INTEGER NOT NULL REFERENCES session_urls_status (session_url_id) ON DELETE CASCADE,
    record_id      INTEGER NOT NULL REFERENCES records (record_id) ON DELETE CASCADE,
    PRIMARY KEY (session_url_id, record_id)
);
