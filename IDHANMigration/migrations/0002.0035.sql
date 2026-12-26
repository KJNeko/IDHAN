-- Respect past deletions without retrying the file or changing its completion time.
UPDATE session_urls_status
SET status         = 'skipped',
    error_message  = NULL,
    error_silenced = false
WHERE status = 'failed_error'
  AND error_message IN ('file import: std::runtime_error: Downloaded file was previously deleted',
                        'file import: Downloaded file was previously deleted',
                        'file import: Download file was previously deleted');

-- Keep any other error from the same subscription run visible.
UPDATE subscriptions s
SET last_error = (SELECT min(COALESCE(work.error_message, 'Subscription download work failed'))
                  FROM session_urls_status work
                  WHERE work.root_id = (SELECT root.session_url_id
                                        FROM session_urls_status root
                                        WHERE root.session_id = s.session_id
                                          AND root.parent_id IS NULL
                                          AND root.created_at <= s.last_finished_at
                                        ORDER BY root.session_url_id DESC
                                        LIMIT 1)
                    AND work.status NOT IN ('completed', 'skipped', 'active', 'pending'))
WHERE s.last_error IN ('file import: std::runtime_error: Downloaded file was previously deleted',
                       'file import: Downloaded file was previously deleted',
                       'file import: Download file was previously deleted');
