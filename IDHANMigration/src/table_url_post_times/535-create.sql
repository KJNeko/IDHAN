CREATE TABLE url_post_times
(
    url_id    INTEGER PRIMARY KEY REFERENCES urls (url_id) ON DELETE CASCADE,
    posted_at TIMESTAMP NOT NULL
);
