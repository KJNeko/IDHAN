ALTER TABLE subscriptions
    ADD CONSTRAINT subscriptions_active_session_id_fkey
        FOREIGN KEY (active_session_id) REFERENCES download_sessions (session_id) ON DELETE SET NULL,
    ADD CONSTRAINT subscriptions_last_session_id_fkey
        FOREIGN KEY (last_session_id) REFERENCES download_sessions (session_id) ON DELETE SET NULL,
    ADD CONSTRAINT subscriptions_session_id_fkey
        FOREIGN KEY (session_id) REFERENCES download_sessions (session_id) ON DELETE SET NULL;
