ALTER TABLE subscriptions
    ADD COLUMN rate_post_count     BIGINT,
    ADD COLUMN rate_window_seconds BIGINT;
