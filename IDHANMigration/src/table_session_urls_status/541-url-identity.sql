ALTER TABLE session_urls_status
    ADD COLUMN url_id INTEGER REFERENCES urls (url_id) ON DELETE SET NULL,
    ADD CONSTRAINT session_urls_status_url_id_check CHECK (url_id IS NULL OR url IS NOT NULL);
