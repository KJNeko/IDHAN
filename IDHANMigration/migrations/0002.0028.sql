-- A parser can import several files per item, including blobs with no reusable URL.
CREATE TABLE pending_import_metadata
(
    import_id      bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    session_url_id integer NOT NULL REFERENCES session_urls_status ON DELETE CASCADE,
    record_id      bigint  NOT NULL REFERENCES records ON DELETE CASCADE,
    metadata       json    NOT NULL,
    source_url     text    NOT NULL,
    posted_us      bigint,
    source_us      bigint,
    recommend      boolean NOT NULL
);

CREATE INDEX pending_import_metadata_item ON pending_import_metadata (session_url_id, import_id);
