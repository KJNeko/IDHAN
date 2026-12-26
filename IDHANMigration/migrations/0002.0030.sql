-- Look up subscriptions by record for file metadata.
CREATE INDEX subscriptions_log_record_idx ON subscriptions_log (record_id, subscription_id);
CREATE INDEX session_url_records_record_idx ON session_url_records (record_id, session_url_id);
