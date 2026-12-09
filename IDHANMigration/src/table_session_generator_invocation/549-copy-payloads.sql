INSERT INTO session_generator_invocation (session_url_id, payload)
SELECT session_url_id, generator_invocation
FROM session_urls_status
WHERE generator_invocation IS NOT NULL;
