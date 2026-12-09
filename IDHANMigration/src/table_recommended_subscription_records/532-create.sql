CREATE TABLE recommended_subscription_records
(
    recommendation_id INTEGER NOT NULL REFERENCES recommended_subscriptions (recommendation_id) ON DELETE CASCADE,
    record_id         INTEGER NOT NULL REFERENCES records (record_id) ON DELETE CASCADE,
    PRIMARY KEY (recommendation_id, record_id)
);
