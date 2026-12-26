-- Count attempts in their completion second. Earlier rows contain byte history only.
ALTER TABLE bandwidth_logs
    ADD COLUMN requests         bigint NOT NULL DEFAULT 0,
    ADD COLUMN redirects        bigint NOT NULL DEFAULT 0,
    ADD COLUMN client_errors    bigint NOT NULL DEFAULT 0,
    ADD COLUMN server_errors    bigint NOT NULL DEFAULT 0,
    ADD COLUMN rate_limited     bigint NOT NULL DEFAULT 0,
    ADD COLUMN transport_errors bigint NOT NULL DEFAULT 0,
    ADD COLUMN canceled         bigint NOT NULL DEFAULT 0,
    ADD COLUMN duration_ms      bigint NOT NULL DEFAULT 0;
