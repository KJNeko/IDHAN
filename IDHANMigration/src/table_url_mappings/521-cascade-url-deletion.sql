ALTER TABLE url_mappings
    DROP CONSTRAINT url_mappings_url_id_fkey,
    ADD CONSTRAINT url_mappings_url_id_fkey
        FOREIGN KEY (url_id) REFERENCES urls (url_id) ON DELETE CASCADE;
