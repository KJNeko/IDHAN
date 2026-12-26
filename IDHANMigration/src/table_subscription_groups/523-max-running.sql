ALTER TABLE subscription_groups
    ADD COLUMN max_running INTEGER NOT NULL DEFAULT 1 CHECK (max_running BETWEEN 1 AND 100);
