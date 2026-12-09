ALTER TABLE subscriptions
    ALTER COLUMN latest_post_at TYPE TIMESTAMP USING latest_post_at AT TIME ZONE 'UTC';
