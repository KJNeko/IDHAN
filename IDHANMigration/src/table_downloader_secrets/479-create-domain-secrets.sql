CREATE TABLE downloader_secrets
(
    hostname TEXT PRIMARY KEY,
    secrets  JSONB NOT NULL CHECK (jsonb_typeof(secrets) = 'object')
);
