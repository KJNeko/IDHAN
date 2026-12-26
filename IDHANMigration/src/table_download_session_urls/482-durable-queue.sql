ALTER TABLE download_session_urls
    ADD COLUMN request_url TEXT,
    ADD COLUMN comparison_key TEXT,
    ADD COLUMN inherited_tags JSONB,
    ADD COLUMN parser_id TEXT,
    ADD COLUMN url_class TEXT,
    ADD COLUMN site_origin TEXT,
    ADD COLUMN parser_discovered BOOLEAN NOT NULL DEFAULT false,
    ADD COLUMN deferred_reason TEXT;
