UPDATE session_urls_status AS work
SET url_id = urls.url_id
FROM urls
WHERE work.url = urls.url;
