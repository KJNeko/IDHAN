UPDATE subscriptions
SET run_requested = true,
    dead          = false
WHERE dead
  AND NOT initial_sync_complete
  AND session_id IS NULL;
