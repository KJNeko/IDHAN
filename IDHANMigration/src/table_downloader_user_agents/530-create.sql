CREATE TABLE downloader_user_agents
(
    hostname   TEXT PRIMARY KEY,
    user_agent TEXT NOT NULL CHECK (user_agent <> '')
);
