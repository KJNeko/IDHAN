UPDATE subscriptions
SET session_id     = COALESCE(active_session_id, session_id, last_session_id),
    active_root_id = CASE WHEN active_session_id IS NOT NULL THEN active_root_id END
WHERE active_session_id IS NOT NULL
   OR last_session_id IS NOT NULL
   OR active_root_id IS NOT NULL;

ALTER TABLE subscriptions
    DROP COLUMN active_session_id,
    DROP COLUMN last_session_id;

CREATE INDEX subscriptions_due_idx ON subscriptions (next_run_at)
    WHERE enabled AND active_root_id IS NULL;
