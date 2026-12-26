DROP TABLE download_sessions;

CREATE TABLE download_sessions
(
    session_id   SERIAL PRIMARY KEY,
    name         TEXT    NOT NULL,
    subscription BOOLEAN NOT NULL DEFAULT FALSE
);

CREATE UNIQUE INDEX download_sessions_name_lower_idx ON download_sessions (lower(name));
