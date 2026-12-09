ALTER TABLE subscription_groups
    ALTER COLUMN interval_seconds SET DEFAULT 2592000,
    ADD COLUMN target_files_per_check INTEGER NOT NULL DEFAULT 4 CHECK (target_files_per_check > 0);
