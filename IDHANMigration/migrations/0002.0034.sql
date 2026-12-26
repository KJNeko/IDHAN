ALTER TABLE session_urls_status
    ADD COLUMN error_silenced boolean NOT NULL DEFAULT false,
    ADD CONSTRAINT session_error_silenced_only_when_failed
        CHECK (NOT error_silenced OR status = 'failed_error');
