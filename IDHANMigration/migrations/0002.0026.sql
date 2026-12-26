-- Only explicit file referers survive session deletion.
CREATE TABLE url_referers
(
    target_url_id  integer PRIMARY KEY REFERENCES urls (url_id) ON DELETE CASCADE,
    referer_url_id integer NOT NULL REFERENCES urls (url_id) ON DELETE CASCADE,
    CHECK (referer_url_id <> target_url_id)
);

CREATE INDEX url_referers_referer_idx ON url_referers (referer_url_id);

-- Keep the most recent matching file import for each target.
INSERT INTO url_referers (target_url_id, referer_url_id)
SELECT DISTINCT ON (target.url_id) target.url_id, source.url_id
FROM session_url_import AS job
         JOIN session_urls_status AS child USING (session_url_id)
         JOIN urls AS target ON target.url_id = child.url_id
         CROSS JOIN LATERAL jsonb_array_elements(
        CASE WHEN jsonb_typeof(job.payload -> 'headers') = 'array' THEN job.payload -> 'headers' ELSE '[]'::jsonb END
                            ) AS header(pair)
-- Gelbooru builds page,s,id but the URL registry sorts the stored query by key.
         JOIN urls AS source ON source.url IN (
                                               header.pair ->> 1,
                                               regexp_replace(header.pair ->> 1,
                                                              '^https://gelbooru[.]com/index[.]php[?]page=post&s=view&id=([0-9]+)$',
                                                              'https://gelbooru.com/index.php?id=\1&page=post&s=view')
    )
WHERE lower(header.pair ->> 0) = 'referer'
  AND (
    (target.url LIKE 'https://i.pximg.net/%'
        AND source.url LIKE 'https://www.pixiv.net/artworks/%')
        OR (target.url ~ '^https://img[1-4][.]gelbooru[.]com/images/'
        AND source.url ~
            '^https://gelbooru[.]com/index[.]php[?](page=post&s=view&id=[0-9]+|id=[0-9]+&page=post&s=view)$')
    )
ORDER BY target.url_id, child.created_at DESC, child.session_url_id DESC, source.url_id DESC;
