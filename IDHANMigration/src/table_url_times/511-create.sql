CREATE TABLE url_times
(
    url_id      INTEGER PRIMARY KEY REFERENCES urls (url_id) ON DELETE CASCADE,
    source_time TIMESTAMP NOT NULL
);
