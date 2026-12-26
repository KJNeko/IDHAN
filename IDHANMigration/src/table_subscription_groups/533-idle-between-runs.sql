ALTER TABLE subscription_groups
    ADD COLUMN idle_seconds         BIGINT NOT NULL DEFAULT 0 CHECK (idle_seconds BETWEEN 0 AND 31536000),
    ADD COLUMN last_run_finished_at TIMESTAMP;
