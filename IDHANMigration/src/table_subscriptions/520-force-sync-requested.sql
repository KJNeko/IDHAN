ALTER TABLE subscriptions
    ADD COLUMN force_sync_requested BOOLEAN NOT NULL DEFAULT false;
