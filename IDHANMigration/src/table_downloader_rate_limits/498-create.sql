CREATE TABLE downloader_rate_limits
(
    paused_until TIMESTAMPTZ NOT NULL,
    hostname     TEXT PRIMARY KEY
);
