ALTER TYPE session_url_status ADD VALUE 'unavailable';

ALTER TABLE session_urls_status
    ADD COLUMN unavailable_reason text;
