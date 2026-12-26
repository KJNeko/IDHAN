DROP INDEX subscriptions_due_idx;

ALTER TABLE subscriptions
    DROP COLUMN active_root_id;

CREATE INDEX subscriptions_due_idx ON subscriptions (next_run_at)
    WHERE enabled;
