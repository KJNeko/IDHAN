ALTER TABLE subscriptions
    DROP CONSTRAINT subscriptions_active_session_id_fkey,
    DROP CONSTRAINT subscriptions_last_session_id_fkey,
    DROP CONSTRAINT subscriptions_session_id_fkey;

UPDATE subscriptions
SET active_session_id = NULL,
    last_session_id   = NULL,
    session_id        = NULL,
    active_root_id    = NULL
WHERE active_session_id IS NOT NULL
   OR last_session_id IS NOT NULL
   OR session_id IS NOT NULL
   OR active_root_id IS NOT NULL;
