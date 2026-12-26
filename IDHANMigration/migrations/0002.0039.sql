-- A value added with ALTER TYPE cannot be used in the same transaction, so replace the type.
ALTER TYPE session_url_status RENAME TO session_url_status_old;

CREATE TYPE session_url_status AS ENUM (
    'pending',
    'active',
    'canceled',
    'failed_error',
    'completed',
    'skipped',
    'skipped_unparsable'
    );

ALTER TABLE session_urls_status
    DROP CONSTRAINT session_error_silenced_only_when_failed,
    ALTER COLUMN status DROP DEFAULT;

ALTER TABLE session_urls_status
    ALTER COLUMN status TYPE session_url_status USING status::text::session_url_status;

ALTER TABLE session_urls_status
    ALTER COLUMN status SET DEFAULT 'pending',
    ADD CONSTRAINT session_error_silenced_only_when_failed
        CHECK (NOT error_silenced OR status = 'failed_error');

DROP TYPE session_url_status_old;

UPDATE session_urls_status
SET status         = 'skipped_unparsable',
    error_message  = NULL,
    error_silenced = false
WHERE status = 'failed_error'
  AND error_message LIKE '%: No parser handled this URL';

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
                    AND work.status NOT IN ('completed', 'skipped', 'skipped_unparsable', 'active', 'pending'))
WHERE s.last_error LIKE '%: No parser handled this URL';
