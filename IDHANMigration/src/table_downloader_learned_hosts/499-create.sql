CREATE TABLE downloader_learned_hosts
(
    parser_id    TEXT NOT NULL,
    origin       TEXT NOT NULL,
    url_class_id TEXT NOT NULL,
    PRIMARY KEY (origin, url_class_id, parser_id)
);
