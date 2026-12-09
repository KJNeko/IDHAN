CREATE TABLE subscription_values
(
    subscription_id  INTEGER NOT NULL REFERENCES subscriptions (subscription_id) ON DELETE CASCADE,
    key              TEXT    NOT NULL,
    value            JSONB   NOT NULL,
    lifetime_seconds BIGINT CHECK (lifetime_seconds >= 0),
    expires_at       TIMESTAMP,
    PRIMARY KEY (subscription_id, key),
    CHECK ((lifetime_seconds IS NULL) = (expires_at IS NULL))
);
