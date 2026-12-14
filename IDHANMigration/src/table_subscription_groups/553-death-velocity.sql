ALTER TABLE subscription_groups
    ADD COLUMN death_post_count     INTEGER NOT NULL DEFAULT 1 CHECK (death_post_count >= 0),
    ADD COLUMN death_period_seconds BIGINT  NOT NULL DEFAULT 15552000
        CHECK (death_period_seconds BETWEEN 86400 AND 315360000);
