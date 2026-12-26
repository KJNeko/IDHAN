ALTER TABLE session_url_records
    ADD COLUMN imported_time TIMESTAMP WITHOUT TIME ZONE,
    ADD COLUMN existing      BOOLEAN;
