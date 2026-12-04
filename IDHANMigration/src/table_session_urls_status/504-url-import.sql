ALTER TABLE session_urls_status
    ADD COLUMN url_import JSONB,
    ADD CONSTRAINT session_urls_status_url_import_check
        CHECK (url_import IS NULL OR (url IS NOT NULL AND parent_id IS NOT NULL));
