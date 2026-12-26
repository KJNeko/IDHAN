CREATE TABLE download_session_url_records
(
    download_session_id     BIGINT  NOT NULL,
    download_session_url_id INTEGER NOT NULL,
    record_id               INTEGER NOT NULL REFERENCES records (record_id) ON DELETE CASCADE,
    was_imported            BOOLEAN NOT NULL,
    PRIMARY KEY (download_session_id, download_session_url_id, record_id),
    FOREIGN KEY (download_session_id, download_session_url_id)
        REFERENCES download_session_urls (download_session_id, download_session_url_id) ON DELETE CASCADE
);

INSERT INTO download_session_url_records (download_session_id, download_session_url_id, record_id, was_imported)
SELECT download_session_id, download_session_url_id, record_id, state = 'imported'
FROM download_session_urls
WHERE record_id IS NOT NULL
ON CONFLICT DO NOTHING;
