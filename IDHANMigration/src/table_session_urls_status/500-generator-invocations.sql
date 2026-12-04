ALTER TABLE session_urls_status
    ALTER COLUMN url DROP NOT NULL,
    ADD COLUMN generator_invocation JSONB,
    ADD CONSTRAINT session_urls_status_input_check
        CHECK (num_nonnulls(url, generator_invocation) = 1);
