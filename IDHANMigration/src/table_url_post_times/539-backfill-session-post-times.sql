-- Prefer an exact post URL match. Otherwise the record must link to only one post URL.
INSERT INTO url_post_times (url_id, posted_at)
SELECT post.url_id, min(result.posted_at)
FROM session_url_records AS result
         JOIN session_urls_status AS work USING (session_url_id)
         CROSS JOIN LATERAL (
    SELECT COALESCE(min(u.url_id) FILTER (WHERE u.url = work.url),
                    CASE WHEN count(*) = 1 THEN min(u.url_id) END) AS url_id
    FROM url_mappings AS mapping
             JOIN urls AS u USING (url_id)
    WHERE mapping.record_id = result.record_id
      AND u.url_type = 'post'
    ) AS post
WHERE result.posted_at IS NOT NULL
  AND post.url_id IS NOT NULL
GROUP BY post.url_id
ON CONFLICT (url_id) DO NOTHING;
