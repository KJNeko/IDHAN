INSERT INTO session_url_import (session_url_id, payload)
SELECT session_url_id, url_import
FROM session_urls_status
WHERE url_import IS NOT NULL;
