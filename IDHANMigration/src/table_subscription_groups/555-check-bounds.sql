ALTER TABLE subscription_groups
    ADD COLUMN min_interval_seconds BIGINT NOT NULL DEFAULT 3600
        CHECK (min_interval_seconds BETWEEN 60 AND 31536000),
    ADD COLUMN max_interval_seconds BIGINT NOT NULL DEFAULT 604800
        CHECK (max_interval_seconds BETWEEN 60 AND 31536000),
    ADD CONSTRAINT subscription_groups_interval_bounds_check CHECK (min_interval_seconds <= max_interval_seconds);
